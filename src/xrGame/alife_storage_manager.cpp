////////////////////////////////////////////////////////////////////////////
//	Module 		: alife_storage_manager.cpp
//	Created 	: 25.12.2002
//  Modified 	: 12.05.2004
//	Author		: Dmitriy Iassenev
//	Description : ALife Simulator storage manager
////////////////////////////////////////////////////////////////////////////

#include "stdafx.h"
#include "alife_storage_manager.h"
#include <io.h>
#include <memory>
#include "alife_simulator_header.h"
#include "alife_time_manager.h"
#include "alife_spawn_registry.h"
#include "alife_object_registry.h"
#include "alife_graph_registry.h"
#include "alife_group_registry.h"
#include "alife_registry_container.h"
#include "xrserver.h"
#include "level.h"
#include "Actor.h"
#include "VrWeaponInteraction.h"
#include "../xrEngine/x_ray.h"
#include "saved_game_wrapper.h"
#include "string_table.h"
#include "../xrEngine/igame_persistent.h"
#include "autosave_manager.h"
//Alundaio
#ifdef ENGINE_LUA_ALIFE_STORAGE_MANAGER_CALLBACKS
#include "pch_script.h"
#include "../../xrServerEntities/script_engine.h"
#endif
//-Alundaio

extern XRCORE_API string_path g_bug_report_file;

using namespace ALife;
#ifdef ENGINE_LUA_ALIFE_STORAGE_MANAGER_CALLBACKS
 //Alundaio
#endif

extern string_path g_last_saved_game;

CALifeStorageManager::~CALifeStorageManager()
{
	*g_last_saved_game = 0;
}

namespace
{
	// A save is written beside its file and moved over it once complete, so
	// a write that fails leaves the previous save as it was (the engine's
	// writer truncated it first, and asserted on a full disk). The file is
	// opened before anything is prepared for saving: a save that cannot be
	// written changes nothing in the running game.
	class SaveFileWriter
	{
		string_path m_path{};
		string_path m_temp{};
		FILE* m_file = nullptr;
		bool m_ok = false;

	public:
		~SaveFileWriter() { Abort(); }
		LPCSTR Path() const { return m_path; }
		bool Open(LPCSTR save_file_name)
		{
			FS.update_path(m_path, "$game_saves$", save_file_name);
			strconcat(sizeof(m_temp), m_temp, m_path, ".tmp");
			VerifyPath(m_temp);
			const errno_t error = fopen_s(&m_file, m_temp, "wb");
			if (error) m_file = nullptr;
			m_ok = m_file != nullptr;
			if (!m_ok) Msg("! Cannot save the game: '%s' could not be created (errno %d)", m_temp, int(error));
			return m_ok && CanReplace();
		}
		// What can be known before anything is prepared: the save it replaces
		// can be replaced, and the disk has room for the new one (reserved).
		// Preparing resolves VR weapon state in the running game (rounds are
		// kept), as a save that succeeds does; only a device error, a save
		// larger than its reservation on a full disk, or the old save locked
		// at the final replace can still fail after it.
		bool CanReplace()
		{
			u64 existing = 0;
			const DWORD attributes = GetFileAttributesA(m_path);
			if (attributes != INVALID_FILE_ATTRIBUTES)
			{
				if (attributes & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_DIRECTORY))
					return Refuse("is read-only", 0);
				const HANDLE file = CreateFileA(m_path, DELETE | FILE_READ_ATTRIBUTES,
					FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
				if (file == INVALID_HANDLE_VALUE)
					return Refuse("cannot be replaced", GetLastError());
				LARGE_INTEGER size{};
				if (GetFileSizeEx(file, &size)) existing = u64(size.QuadPart);
				CloseHandle(file);
			}
			string_path folder;
			xr_strcpy(folder, m_path);
			if (char* slash = strrchr(folder, '\\')) slash[1] = 0;
			ULARGE_INTEGER free_bytes{};
			// Twice the save it replaces (at least 4 MB): the new one is
			// written beside it.
			const u64 needed = 2 * _max(existing, u64(4u << 20));
			if (GetDiskFreeSpaceExA(folder, &free_bytes, nullptr, nullptr) && free_bytes.QuadPart < needed)
				return Refuse("does not fit on the disk", 0);
			// The new save's room taken now, before anything is prepared (the
			// size of the save it replaces and a quarter more, at least 4 MB):
			// a disk filling up meanwhile fails here, not in the write after
			// VR weapons were resolved. Commit trims it to what was written.
			const u64 reserve = _max(existing + existing / 4, u64(4u << 20));
			const HANDLE handle = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(m_file)));
			LARGE_INTEGER end{};
			end.QuadPart = LONGLONG(reserve);
			const LARGE_INTEGER start{};
			if (handle == INVALID_HANDLE_VALUE || !SetFilePointerEx(handle, end, nullptr, FILE_BEGIN) ||
				!SetEndOfFile(handle) || !SetFilePointerEx(handle, start, nullptr, FILE_BEGIN))
				return Refuse("does not fit on the disk", GetLastError());
			fseek(m_file, 0, SEEK_SET);
			return true;
		}
		bool Refuse(LPCSTR why, DWORD error)
		{
			Msg("! Cannot save the game: '%s' %s (error %u)", m_path, why, error);
			Abort();
			m_ok = false;
			return false;
		}
		void Write(const void* data, size_t size)
		{
			if (m_ok && size && fwrite(data, size, 1, m_file) != 1)
			{
				Msg("! Cannot save the game: writing '%s' failed (errno %d); the disk may be full", m_temp, errno);
				m_ok = false;
			}
		}
		void Write(u32 value) { Write(&value, sizeof(value)); }
		// The written file replaces the save; false leaves the old one.
		bool Commit()
		{
			if (!m_file) return false;
			m_ok = m_ok && fflush(m_file) == 0;
			// Trimmed to what was written (the room reserved at Open).
			if (m_ok)
			{
				const __int64 written = _ftelli64(m_file);
				m_ok = written >= 0 && _chsize_s(_fileno(m_file), written) == 0;
				if (!m_ok) Msg("! Cannot save the game: '%s' could not be trimmed (errno %d)", m_temp, errno);
			}
			m_ok = fclose(m_file) == 0 && m_ok;
			m_file = nullptr;
			if (!m_ok)
			{
				DeleteFileA(m_temp);
				return false;
			}
			if (!MoveFileExA(m_temp, m_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
			{
				Msg("! Cannot save the game: '%s' could not be replaced (error %u)", m_path, GetLastError());
				DeleteFileA(m_temp);
				return false;
			}
			// The file system's index holds each file's size: a save written
			// past it is read with the size it had before.
			FS.rescan_path(FS.get_path("$game_saves$")->m_Path, FALSE);
			return true;
		}
		void Abort()
		{
			if (!m_file) return;
			fclose(m_file);
			m_file = nullptr;
			DeleteFileA(m_temp);
		}
	};
}

namespace
{
	// The writer prepare_save opened, and the file it is for.
	std::unique_ptr<SaveFileWriter> g_prepared_writer;
	string_path g_prepared_name{};
	// The file name a save of this name is written to (as save_game names it).
	void SaveFileName(LPCSTR save_name_no_check, string_path& file_name)
	{
		string_path save_name;
		strncpy_s(save_name, sizeof(save_name), save_name_no_check,
		          sizeof(save_name) - 5 - xr_strlen(SAVE_EXTENSION) - xr_strlen(FS.get_path("$game_saves$")->m_Path));
		strconcat(sizeof(file_name), file_name, save_name, SAVE_EXTENSION);
	}
}

bool CALifeStorageManager::prepare_save(LPCSTR save_name)
{
	g_prepared_writer.reset();
	string_path file_name;
	SaveFileName(save_name, file_name);
	auto writer = std::make_unique<SaveFileWriter>();
	if (!writer->Open(file_name)) return false; // closed and removed with it
	g_prepared_writer = std::move(writer);
	xr_strcpy(g_prepared_name, file_name);
	return true;
}

bool CALifeStorageManager::save(LPCSTR save_name_no_check, bool update_name)
{
	return save_game(save_name_no_check, update_name, false);
}

bool CALifeStorageManager::save_game(LPCSTR save_name_no_check, bool update_name, bool prepare_objects)
{
	PROF_EVENT(PROF_CAT(IO));
	m_last_save_ok = false;
	LPCSTR game_saves_path = FS.get_path("$game_saves$")->m_Path;

	string_path save_name;
	strncpy_s(save_name, sizeof(save_name), save_name_no_check,
	          sizeof(save_name) - 5 - xr_strlen(SAVE_EXTENSION) - xr_strlen(game_saves_path));

	string_path last_saved;
	xr_strcpy(last_saved, g_last_saved_game);
	xr_strcpy(g_last_saved_game, save_name);

	string_path save;
	xr_strcpy(save, m_save_name);
	if (save_name)
	{
		strconcat(sizeof(m_save_name), m_save_name, save_name, SAVE_EXTENSION);
	}
	else
	{
		if (!xr_strlen(m_save_name))
		{
			Log("There is no file name specified!");
			return false;
		}
	}

	// The writer opened for this save before its preparation (prepare_save),
	// else a new one. One for another name is dropped (its file removed).
	std::unique_ptr<SaveFileWriter> prepared = std::move(g_prepared_writer);
	const bool reuse = prepared && !xr_strcmp(g_prepared_name, m_save_name);
	*g_prepared_name = 0;
	if (!reuse) prepared.reset();
	SaveFileWriter fresh;
	SaveFileWriter& file = reuse ? *prepared : fresh;
	if (!reuse && !file.Open(m_save_name))
	{
		// Nothing was prepared or written: the game, its current save name
		// and the previous save stay as they were.
		xr_strcpy(m_save_name, save);
		xr_strcpy(g_last_saved_game, last_saved);
		return false;
	}
	// Only once the file is open: preparing resolves transient VR weapon
	// state (held magazines, an unracked chamber) into native ammunition.
	if (prepare_objects)
		prepare_objects_for_save();

	//Alundaio: To get the savegame fname to make our own custom save states
#ifdef ENGINE_LUA_ALIFE_STORAGE_MANAGER_CALLBACKS
	::luabind::functor<void> funct1;
	if (ai().script_engine().functor("alife_storage_manager.CALifeStorageManager_before_save", funct1))
		funct1((LPCSTR)m_save_name);
#endif
	//-Alundaio

	u32 source_count;
	u32 dest_count;
	void* dest_data;
	{
		CMemoryWriter stream;
		header().save(stream);
		time_manager().save(stream);
		spawns().save(stream);
		objects().save(stream);
		registry().save(stream);

		source_count = stream.tell();
		void* source_data = stream.pointer();
		dest_count = rtc_csize(source_count);
		dest_data = xr_malloc(dest_count);
		dest_count = rtc_compress(dest_data, dest_count, source_data, source_count);
	}

	file.Write(u32(-1));
	file.Write(u32(ALIFE_VERSION));

	file.Write(source_count);
	file.Write(dest_data, dest_count);
	xr_free(dest_data);
	if (!file.Commit())
	{
		Msg("! Game %s was not saved; the previous save is unchanged", m_save_name);
		xr_strcpy(m_save_name, save);
		xr_strcpy(g_last_saved_game, last_saved);
		return false;
	}
	m_last_save_ok = true;
#ifdef DEBUG
	Msg							("* Game %s is successfully saved to file '%s' (%d bytes compressed to %d)",m_save_name,file.Path(),source_count,dest_count + 4);
#else // DEBUG
	Msg("* Game %s is successfully saved to file '%s'", m_save_name, file.Path());
#endif // DEBUG

	//Alundaio: To get the savegame fname to make our own custom save states
#ifdef ENGINE_LUA_ALIFE_STORAGE_MANAGER_CALLBACKS
	::luabind::functor<void> funct2;
	if (ai().script_engine().functor("alife_storage_manager.CALifeStorageManager_save", funct2))
		funct2((LPCSTR)m_save_name);
#endif
	//-Alundaio

	if (!update_name)
		xr_strcpy(m_save_name, save);
	return true;
}

void CALifeStorageManager::load(void* buffer, const u32& buffer_size, LPCSTR file_name)
{
	//Alundaio: So we can get the fname to make our own custom save states
#ifdef ENGINE_LUA_ALIFE_STORAGE_MANAGER_CALLBACKS
	::luabind::functor<void> funct;
	if (ai().script_engine().functor("alife_storage_manager.CALifeStorageManager_load", funct))
		funct(file_name);
#endif
	//-Alundaio

	IReader source(buffer, buffer_size);
	header().load(source);
	time_manager().load(source);
	spawns().load(source, file_name);
	graph().on_load();
	objects().load(source);
	spawns().remap_legacy(objects().objects());

	VERIFY(can_register_objects());
	can_register_objects(false);
	CALifeObjectRegistry::OBJECT_REGISTRY::iterator B = objects().objects().begin();
	CALifeObjectRegistry::OBJECT_REGISTRY::iterator E = objects().objects().end();
	CALifeObjectRegistry::OBJECT_REGISTRY::iterator I;
	for (I = B; I != E; ++I)
	{
		ALife::_OBJECT_ID id = (*I).second->ID;
		(*I).second->ID = server().PerformIDgen(id);
		VERIFY(id == (*I).second->ID);
		register_object((*I).second, false);
	}

	registry().load(source);

	can_register_objects(true);

	for (I = B; I != E; ++I)
		(*I).second->on_register();

	if (!g_pGameLevel)
		return;

	Level().autosave_manager().on_game_loaded();
}

bool CALifeStorageManager::load(LPCSTR save_name_no_check)
{
	PROF_EVENT("CALifeStorageManager::load", PROF_CAT(IO));
	LPCSTR game_saves_path = FS.get_path("$game_saves$")->m_Path;

	string_path save_name;
	strncpy_s(save_name, sizeof(save_name), save_name_no_check,
	          sizeof(save_name) - 5 - xr_strlen(SAVE_EXTENSION) - xr_strlen(game_saves_path));

	CTimer timer;
	timer.Start();

	string_path save;
	xr_strcpy(save, m_save_name);
	if (!save_name)
	{
		if (!xr_strlen(m_save_name))
			R_ASSERT2(false, "There is no file name specified!");
	}
	else
	{
		strconcat(sizeof(m_save_name), m_save_name, save_name, SAVE_EXTENSION);
	}
	string_path file_name;
	FS.update_path(file_name, "$game_saves$", m_save_name);

	xr_strcpy(g_last_saved_game, save_name);
	xr_strcpy(g_bug_report_file, file_name);

	IReader* stream;
	stream = FS.r_open(file_name);
	if (!stream)
	{
		Msg("* Cannot find saved game %s", file_name);
		xr_strcpy(m_save_name, save);
		return (false);
	}

	CHECK_OR_EXIT(CSavedGameWrapper::valid_saved_game(*stream),
	              make_string("%s\nSaved game version mismatch or saved game is corrupted",file_name));
	/*
		string512					temp;
		strconcat					(sizeof(temp),temp,CStringTable().translate("st_loading_saved_game").c_str()," \"",save_name,SAVE_EXTENSION,"\"");
		g_pGamePersistent->LoadTitle(temp);
	*/
	g_pGamePersistent->LoadTitle();

	unload();
	reload(m_section);

	u32 source_count = stream->r_u32();
	void* source_data = xr_malloc(source_count);
	rtc_decompress(source_data, source_count, stream->pointer(), stream->length() - 3 * sizeof(u32));
	FS.r_close(stream);
	load(source_data, source_count, file_name);
	xr_free(source_data);

	groups().on_after_game_load();

	VERIFY(graph().actor());

	Msg("* Game %s is successfully loaded from file '%s' (%.3fs)", save_name, file_name, timer.GetElapsed_sec());

	return (true);
}

void CALifeStorageManager::save(NET_Packet& net_packet)
{
	// Preparing happens in save_game, once the file is open (VR weapons).
	PROF_EVENT(PROF_CAT(IO));
	shared_str game_name;
	net_packet.r_stringZ(game_name);
	const bool update_name = !!net_packet.r_u8();
	save_game(*game_name, update_name, true);
}

void CALifeStorageManager::prepare_objects_for_save()
{
	PROF_EVENT(PROF_CAT(IO));
	if (auto* actor=smart_cast<CActor*>(Level().CurrentControlEntity()))
		PrepareVrWeaponSave(*actor);
	Level().ClientSend();
	Level().ClientSave();
}
