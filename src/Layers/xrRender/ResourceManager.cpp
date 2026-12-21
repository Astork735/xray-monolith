// TextureManager.cpp: implementation of the CResourceManager class.
//
//////////////////////////////////////////////////////////////////////

#include "stdafx.h"
#pragma hdrstop

#pragma warning(disable:4995)
#include <d3dx9.h>
#pragma warning(default:4995)

#include "ResourceManager.h"
#include "tss.h"
#include "blenders\blender.h"
#include "blenders\blender_recorder.h"
#include <tbb\parallel_for_each.h>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

//	Already defined in Texture.cpp
void fix_texture_name(LPSTR fn);

/*
void fix_texture_name(LPSTR fn)
{
	LPSTR _ext = strext(fn);
	if(  _ext					&&
	  (0==stricmp(_ext,".tga")	||
		0==stricmp(_ext,".dds")	||
		0==stricmp(_ext,".bmp")	||
		0==stricmp(_ext,".ogm")	) )
		*_ext = 0;
}
*/
//--------------------------------------------------------------------------------------------------------------
template <class T>
BOOL reclaim(xr_vector<T*>& vec, const T* ptr)
{
	xr_vector<T*>::iterator it = vec.begin();
	xr_vector<T*>::iterator end = vec.end();
	for (; it != end; it++)
		if (*it == ptr)
		{
			vec.erase(it);
			return TRUE;
		}
	return FALSE;
}

//--------------------------------------------------------------------------------------------------------------
IBlender* CResourceManager::_GetBlender(LPCSTR Name)
{
	R_ASSERT(Name && Name[0]);

	LPSTR N = LPSTR(Name);
	map_Blender::iterator I = m_blenders.find(N);
#ifdef _EDITOR
	if (I==m_blenders.end())	return 0;
#else
	//	TODO: DX10: When all shaders are ready switch to common path
#if defined(USE_DX10) || defined(USE_DX11)
	if (I == m_blenders.end())
	{
		Msg("DX10: Shader '%s' not found in library.", Name);
		return 0;
	}
#endif
	if (I == m_blenders.end())
	{
		Debug.fatal(DEBUG_INFO, "Shader '%s' not found in library.", Name);
		return 0;
	}
#endif
	else return I->second;
}

IBlender* CResourceManager::_FindBlender(LPCSTR Name)
{
	if (!(Name && Name[0])) return 0;

	LPSTR N = LPSTR(Name);
	map_Blender::iterator I = m_blenders.find(N);
	if (I == m_blenders.end()) return 0;
	else return I->second;
}

void CResourceManager::ED_UpdateBlender(LPCSTR Name, IBlender* data)
{
	LPSTR N = LPSTR(Name);
	map_Blender::iterator I = m_blenders.find(N);
	if (I != m_blenders.end())
	{
		R_ASSERT(data->getDescription().CLS == I->second->getDescription().CLS);
		xr_delete(I->second);
		I->second = data;
	}
	else
	{
		m_blenders.insert(mk_pair(xr_strdup(Name), data));
	}
}

//////////////////////////////////////////////////////////////////////
// Construction/Destruction
//////////////////////////////////////////////////////////////////////
void CResourceManager::_ParseList(sh_list& dest, LPCSTR names)
{
	if (0 == names || 0 == names[0])
		names = "$null";

	ZeroMemory(&dest, sizeof(dest));
	char* P = (char*)names;
	svector<char, 128> N;

	while (*P)
	{
		if (*P == ',')
		{
			// flush
			N.push_back(0);
			strlwr(N.begin());

			fix_texture_name(N.begin());
			//. andy			if (strext(N.begin())) *strext(N.begin())=0;
			dest.push_back(N.begin());
			N.clear();
		}
		else
		{
			N.push_back(*P);
		}
		P++;
	}
	if (N.size())
	{
		// flush
		N.push_back(0);
		strlwr(N.begin());

		fix_texture_name(N.begin());
		//. andy		if (strext(N.begin())) *strext(N.begin())=0;
		dest.push_back(N.begin());
	}
}

ShaderElement* CResourceManager::_CreateElement(ShaderElement& S)
{
	if (S.passes.empty()) return 0;

	xrCriticalSectionGuard guard(creationGuard);

	// Search equal in shaders array
	for (u32 it = 0; it < v_elements.size(); it++)
		if (S.equal(*(v_elements[it]))) return v_elements[it];

	// Create _new_ entry
	ShaderElement* N = xr_new<ShaderElement>(S);
	N->dwFlags |= xr_resource_flagged::RF_REGISTERED;
	v_elements.push_back(N);
	return N;
}

void CResourceManager::_DeleteElement(const ShaderElement* S)
{
	xrCriticalSectionGuard guard(creationGuard);
	if (0 == (S->dwFlags & xr_resource_flagged::RF_REGISTERED)) return;
	if (reclaim(v_elements, S)) return;
	Msg("! ERROR: Failed to find compiled 'shader-element'");
}

Shader* CResourceManager::_cpp_Create(IBlender* B, LPCSTR s_shader, LPCSTR s_textures, LPCSTR s_constants,
                                      LPCSTR s_matrices)
{
	xrCriticalSectionGuard guard(creationGuard);

	CBlender_Compile C;
	Shader S;

	//.
	// if (strstr(s_shader,"transparent"))	__asm int 3;

	// Access to template
	C.BT = B;
	C.bEditor = FALSE;
	C.bDetail = FALSE;

#if defined(USE_DX11)
	C.HudElement = false;
#endif

#ifdef _EDITOR
	if (!C.BT)			{ ELog.Msg(mtError,"Can't find shader '%s'",s_shader); return 0; }
	C.bEditor			= TRUE;
#endif

	// Parse names
	_ParseList(C.L_textures, s_textures);
	_ParseList(C.L_constants, s_constants);
	C.VrSight = CBlender_Compile::IsVrSight(s_shader, s_textures);
	_ParseList(C.L_matrices, s_matrices);

#if defined(USE_DX11)
	if (::Render->hud_loading && RImplementation.o.ssfx_core)
	{
		C.HudElement = true;
	}
#endif

	// Compile element	(LOD0 - HQ)
	{
		C.iElement = 0;
		C.bDetail = m_textures_description.GetDetailTexture(C.L_textures[0], C.detail_texture, C.detail_scaler);
		//.		C.bDetail			= _GetDetailTexture(*C.L_textures[0],C.detail_texture,C.detail_scaler);
		ShaderElement E;
		C._cpp_Compile(&E);
		S.E[0] = _CreateElement(E);
	}

	// Compile element	(LOD1)
	{
		C.iElement = 1;
		//.		C.bDetail			= _GetDetailTexture(*C.L_textures[0],C.detail_texture,C.detail_scaler);
		C.bDetail = m_textures_description.GetDetailTexture(C.L_textures[0], C.detail_texture, C.detail_scaler);
		ShaderElement E;
		C._cpp_Compile(&E);
		S.E[1] = _CreateElement(E);
	}

	// Compile element
	{
		C.iElement = 2;
		C.bDetail = FALSE;
		ShaderElement E;
		C._cpp_Compile(&E);
		S.E[2] = _CreateElement(E);
	}

	// Compile element
	{
		C.iElement = 3;
		C.bDetail = FALSE;
		ShaderElement E;
		C._cpp_Compile(&E);
		S.E[3] = _CreateElement(E);
	}

	// Compile element
	{
		C.iElement = 4;
		C.bDetail = TRUE; //.$$$ HACK :)
		ShaderElement E;
		C._cpp_Compile(&E);
		S.E[4] = _CreateElement(E);
	}

	// Compile element
	{
		C.iElement = 5;
		C.bDetail = FALSE;
		ShaderElement E;
		C._cpp_Compile(&E);
		S.E[5] = _CreateElement(E);
	}

	// Hacky way to remove from the HUD mask transparent stuff. ( Let's try something better later... )
	if (::Render->hud_loading)
	{
		if (strstr(s_shader, "lens"))
			S.E[0]->passes[0]->ps->hud_disabled = TRUE;
	}

	// Search equal in shaders array
	for (u32 it = 0; it < v_shaders.size(); it++)
		if (S.equal(v_shaders[it])) return v_shaders[it];

	// Create _new_ entry
	Shader* N = xr_new<Shader>(S);
	N->dwFlags |= xr_resource_flagged::RF_REGISTERED;
	v_shaders.push_back(N);
	return N;
}

Shader* CResourceManager::_cpp_Create(LPCSTR s_shader, LPCSTR s_textures, LPCSTR s_constants, LPCSTR s_matrices)
{
	//#ifndef DEDICATED_SERVER
#ifndef _EDITOR
	if (!g_dedicated_server)
#endif
	{
		//	TODO: DX10: When all shaders are ready switch to common path
#if defined(USE_DX10) || defined(USE_DX11)
		IBlender* pBlender = _GetBlender(s_shader ? s_shader : "null");
		if (!pBlender) return NULL;
		return _cpp_Create(pBlender, s_shader, s_textures, s_constants, s_matrices);
#else	//	USE_DX10
		return _cpp_Create(_GetBlender(s_shader ? s_shader : "null"), s_shader, s_textures, s_constants, s_matrices);
#endif	//	USE_DX10
		//#else
	}
#ifndef _EDITOR
	else
#endif
	{
		return NULL;
	}
	//#endif
}

Shader* CResourceManager::Create(IBlender* B, LPCSTR s_shader, LPCSTR s_textures, LPCSTR s_constants, LPCSTR s_matrices)
{
	//#ifndef DEDICATED_SERVER
#ifndef _EDITOR
	if (!g_dedicated_server)
#endif
	{
		return _cpp_Create(B, s_shader, s_textures, s_constants, s_matrices);
		//#else
	}
#ifndef _EDITOR
	else
#endif
	{
		return NULL;
		//#endif
	}
}

Shader* CResourceManager::Create(LPCSTR s_shader, LPCSTR s_textures, LPCSTR s_constants, LPCSTR s_matrices)
{
	//#ifndef DEDICATED_SERVER
#ifndef _EDITOR
	if (!g_dedicated_server)
#endif
	{
		//	TODO: DX10: When all shaders are ready switch to common path
#if defined(USE_DX10) || defined(USE_DX11)
		if (_lua_HasShader(s_shader))
			return _lua_Create(s_shader, s_textures);
		else
		{
			Shader* pShader = _cpp_Create(s_shader, s_textures, s_constants, s_matrices);
			if (pShader)
				return pShader;
			else
			{
				if (_lua_HasShader("stub_default"))
					return _lua_Create("stub_default", s_textures);
				else
				{
					FATAL("Can't find stub_default.s");
					return 0;
				}
			}
		}
#else	//	USE_DX10
#ifndef _EDITOR
		if (_lua_HasShader(s_shader))
			return _lua_Create(s_shader, s_textures);
		else
#endif
			return _cpp_Create(s_shader, s_textures, s_constants, s_matrices);
#endif	//	USE_DX10
	}
		//#else
#ifndef _EDITOR
	else
#endif
	{
		return NULL;
	}
	//#endif
}

void CResourceManager::Delete(const Shader* S)
{
	xrCriticalSectionGuard guard(creationGuard);
	if (0 == (S->dwFlags & xr_resource_flagged::RF_REGISTERED)) return;
	if (reclaim(v_shaders, S)) return;
	Msg("! ERROR: Failed to find complete shader");
}

// One worker loading batches of textures in order (BackgroundBegin).
struct CResourceManager::BackgroundLoader
{
	// One texture of a batch. The worker touches only name, surface and mem,
	// never the shared texture (another thread may bind it) or its
	// reference: a plain texture is read into a surface of its own and taken
	// into the shared texture on the main thread (Publish); anything else
	// (video, sequence, GIF) is loaded there. Moved, never copied.
	struct Item
	{
		ref_texture texture;
		xr_string name;
		bool plain = false;
		ID3DBaseTexture* surface = nullptr;
		u32 mem = 0;
		Item() = default;
		Item(const Item&) = delete;
		Item& operator=(const Item&) = delete;
		Item(Item&& other) noexcept { *this = std::move(other); }
		Item& operator=(Item&& other) noexcept
		{
			if (this == &other) return *this;
			_RELEASE(surface);
			texture.swap(other.texture);
			other.texture.destroy();
			name.swap(other.name);
			plain = other.plain;
			surface = other.surface;
			mem = other.mem;
			other.surface = nullptr;
			return *this;
		}
		~Item() { _RELEASE(surface); }
		// Main thread: the shared texture loaded, unless it was meanwhile
		// (bound before this; the worker's surface is then let go).
		void Publish()
		{
			if (!texture) return;
#if defined(USE_DX10) || defined(USE_DX11)
			if (plain)
			{
				texture->LoadFrom(surface, mem);
				surface = nullptr;
				return;
			}
#endif
			if (!texture->flags.bLoaded) texture->Load();
		}
	};
	struct Batch
	{
		u32 ticket = 0;
		// std::vector: xalloc constructs by copy only, and items move.
		std::vector<Item> items;
	};
	std::mutex lock;
	std::condition_variable wake, finished_signal;
	std::deque<Batch> queue;
	// Loaded, their references still held: taken over by the main thread.
	std::vector<Batch> finished;
	u32 next_ticket = 1, done_ticket = 0;
	bool stop = false;
	std::thread worker;
	// Main thread only: loaded batches whose staging textures are still to
	// be moved to the GPU (the next texture of the first is loaded_next), and
	// the last batch wholly there.
	std::deque<Batch> loaded;
	size_t loaded_next = 0;
	u32 finalized_ticket = 0;
	u32 finalize_frame = u32(-1);

	void Run()
	{
		for (;;)
		{
			Batch batch;
			{
				std::unique_lock<std::mutex> guard(lock);
				wake.wait(guard, [&] { return stop || !queue.empty(); });
				if (queue.empty()) return;
				batch = std::move(queue.front());
				queue.pop_front();
			}
#if defined(USE_DX10) || defined(USE_DX11)
			for (Item& item : batch.items)
				if (item.plain) item.surface = CTexture::LoadSurface(item.name.c_str(), item.mem);
#endif
			{
				std::lock_guard<std::mutex> guard(lock);
				done_ticket = batch.ticket;
				finished.push_back(std::move(batch));
			}
			finished_signal.notify_all();
		}
	}
};

void CResourceManager::BackgroundBegin()
{
	xrCriticalSectionGuard guard(creationGuard);
	if (m_background_tracking) return;
	m_background_deferred = bDeferredLoad;
	bDeferredLoad = TRUE;
	m_background_tracking = xr_new<xr_vector<ref_texture>>();
}

u32 CResourceManager::BackgroundEnd()
{
	xr_vector<ref_texture>* tracked;
	{
		xrCriticalSectionGuard guard(creationGuard);
		tracked = m_background_tracking;
		m_background_tracking = nullptr;
		if (tracked) bDeferredLoad = m_background_deferred;
	}
	if (!tracked) return 0;
	u32 ticket = 0;
	if (!tracked->empty() && RDEVICE.b_is_Ready && !m_background_deferred)
	{
#if defined(USE_DX10) || defined(USE_DX11)
		if (!m_background)
		{
			m_background = xr_new<BackgroundLoader>();
			m_background->worker = std::thread([loader = m_background] { loader->Run(); });
		}
		{
			std::lock_guard<std::mutex> guard(m_background->lock);
			ticket = m_background->next_ticket++;
			BackgroundLoader::Batch batch;
			batch.ticket = ticket;
			batch.items.resize(tracked->size());
			for (size_t n = 0; n < tracked->size(); ++n)
			{
				BackgroundLoader::Item& item = batch.items[n];
				item.texture = (*tracked)[n];
				item.name = item.texture->cName.c_str();
				item.plain = CTexture::LoadsPlain(item.name.c_str());
			}
			tracked->clear();
			m_background->queue.push_back(std::move(batch));
		}
		m_background->wake.notify_one();
#else
		// A DX9 device is not used from other threads here.
		for (ref_texture& texture : *tracked)
			texture->Load();
#endif
	}
	// Created while the whole manager defers (a level loading): loaded with
	// the rest by DeferredUpload.
	xr_delete(tracked);
	return ticket;
}

void CResourceManager::BackgroundFinalize(float budget_mb)
{
	if (!m_background) return;
	BackgroundLoader& loader = *m_background;
	{
		std::lock_guard<std::mutex> guard(loader.lock);
		for (BackgroundLoader::Batch& batch : loader.finished)
			loader.loaded.push_back(std::move(batch));
		loader.finished.clear();
	}
	// By size: the copy is the GPU's work, a few ms for 16 MB.
	float moved_mb = 0.f;
	while (!loader.loaded.empty())
	{
		BackgroundLoader::Batch& batch = loader.loaded.front();
		while (loader.loaded_next < batch.items.size())
		{
			if (budget_mb >= 0.f && moved_mb >= budget_mb) return;
			BackgroundLoader::Item& item = batch.items[loader.loaded_next++];
			item.Publish();
			ref_texture& texture = item.texture;
			if (!texture) continue;
#if defined(USE_DX10) || defined(USE_DX11)
			// Loaded as a staging copy: surface_get makes the GPU texture
			// and copies it there, as its first Apply would.
			if (texture->flags.bLoadedAsStaging)
			{
				ID3DBaseTexture* surface = texture->surface_get();
				_RELEASE(surface);
				moved_mb += float(texture->flags.MemoryUsage) / (1024.f * 1024.f);
			}
#endif
		}
		// Its references are released here, on the main thread.
		loader.finalized_ticket = batch.ticket;
		loader.loaded.pop_front();
		loader.loaded_next = 0;
	}
}

bool CResourceManager::BackgroundDone(u32 ticket)
{
	if (!m_background) return true;
	// Up to 16 MB of textures a frame onto the GPU, so none waits for its
	// first draw.
	if (m_background->finalize_frame != RDEVICE.dwFrame)
	{
		m_background->finalize_frame = RDEVICE.dwFrame;
		BackgroundFinalize(16.f);
	}
	return ticket <= m_background->finalized_ticket;
}

void CResourceManager::BackgroundWait(u32 ticket)
{
	if (!m_background || !ticket) return;
	{
		std::unique_lock<std::mutex> guard(m_background->lock);
		m_background->finished_signal.wait(guard, [&] { return ticket <= m_background->done_ticket; });
	}
	BackgroundFinalize(-1.f);
}

void CResourceManager::BackgroundWaitAll()
{
	if (!m_background) return;
	u32 last;
	{
		std::lock_guard<std::mutex> guard(m_background->lock);
		last = m_background->next_ticket - 1;
	}
	BackgroundWait(last);
}

void CResourceManager::BackgroundShutdown()
{
	if (!m_background) return;
	// The worker finishes its queue and stops; nothing is moved to the GPU.
	{
		std::lock_guard<std::mutex> guard(m_background->lock);
		m_background->stop = true;
	}
	m_background->wake.notify_all();
	m_background->worker.join();
	m_background->finished.clear();
	m_background->loaded.clear();
	xr_delete(m_background);
}

void CResourceManager::DeferredUpload()
{
	PROF_EVENT("CResourceManager::DeferredUpload", PROF_CAT(Streaming));
	if (!RDEVICE.b_is_Ready) return;
	BackgroundWaitAll();

	Msg("CResourceManager::DeferredUpload -> START, size = %d", m_textures.size());

	CTimer timer;
	timer.Start();

	tbb::parallel_for_each(m_textures, [&](auto m_tex) { m_tex.second->Load(); });

	Msg("texture loading time: %d", timer.GetElapsed_ms());
}

void CResourceManager::DeferredUnload()
{
	if (!RDEVICE.b_is_Ready)
		return;
	BackgroundWaitAll();

	tbb::parallel_for_each(m_textures, [&](auto m_tex) { m_tex.second->Unload(); });
}

#ifdef _EDITOR
void	CResourceManager::ED_UpdateTextures(AStringVec* names)
{
	// 1. Unload
	if (names){
		for (u32 nid=0; nid<names->size(); nid++)
		{
			map_TextureIt I = m_textures.find	((*names)[nid].c_str());
			if (I!=m_textures.end())	I->second->Unload();
		}
	}else{
		for (map_TextureIt t=m_textures.begin(); t!=m_textures.end(); t++)
			t->second->Unload();
	}

	// 2. Load
	// DeferredUpload	();
}
#endif

void CResourceManager::_GetMemoryUsage(u32& m_base, u32& c_base, u32& m_lmaps, u32& c_lmaps)
{
	m_base = c_base = m_lmaps = c_lmaps = 0;

	map_Texture::iterator I = m_textures.begin();
	map_Texture::iterator E = m_textures.end();
	for (; I != E; I++)
	{
		u32 m = I->second->flags.MemoryUsage;
		if (strstr(I->first, "lmap"))
		{
			c_lmaps ++;
			m_lmaps += m;
		}
		else
		{
			c_base ++;
			m_base += m;
		}
	}
}

void CResourceManager::_DumpMemoryUsage()
{
	xr_multimap<u32, std::pair<u32, shared_str>> mtex;

	// sort
	{
		map_Texture::iterator I = m_textures.begin();
		map_Texture::iterator E = m_textures.end();
		for (; I != E; I++)
		{
			u32 m = I->second->flags.MemoryUsage;
			shared_str n = I->second->cName;
			mtex.insert(mk_pair(m, mk_pair(I->second->dwReference.load(std::memory_order_relaxed), n)));
		}
	}

	// dump
	{
		xr_multimap<u32, std::pair<u32, shared_str>>::iterator I = mtex.begin();
		xr_multimap<u32, std::pair<u32, shared_str>>::iterator E = mtex.end();
		for (; I != E; I++)
			Msg("* %4.1f : [%4d] %s", float(I->first) / 1024.f, I->second.first, I->second.second.c_str());
	}
}

void CResourceManager::Evict()
{
	//	TODO: DX10: check if we really need this method
#if !defined(USE_DX10) && !defined(USE_DX11)
	CHK_DX(HW.pDevice->EvictManagedResources());
#endif	//	USE_DX10
}

/*
BOOL	CResourceManager::_GetDetailTexture(LPCSTR Name,LPCSTR& T, R_constant_setup* &CS)
{
	LPSTR N = LPSTR(Name);
	map_TD::iterator I = m_td.find	(N);
	if (I!=m_td.end())
	{
		T	= I->second.T;
		CS	= I->second.cs;
		return TRUE;
	} else {
		return FALSE;
	}
}*/
