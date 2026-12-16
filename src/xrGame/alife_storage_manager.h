////////////////////////////////////////////////////////////////////////////
//	Module 		: alife_storage_manager.h
//	Created 	: 25.12.2002
//  Modified 	: 12.05.2004
//	Author		: Dmitriy Iassenev
//	Description : ALife Simulator storage manager
////////////////////////////////////////////////////////////////////////////

#pragma once

#include "alife_simulator_base.h"

class NET_Packet;

class CALifeStorageManager : public virtual CALifeSimulatorBase
{
	friend class CALifeUpdatePredicate;
protected:
	typedef CALifeSimulatorBase inherited;

protected:
	string_path m_save_name;
	LPCSTR m_section;

private:
	void prepare_objects_for_save();
	// prepare_objects: resolve the objects' transient state for saving, once
	// the file is known to be writable (an explicit save, not a level change).
	// False when nothing was saved (the previous save, if any, is unchanged).
	bool save_game(LPCSTR save_name, bool update_name, bool prepare_objects);
	void load(void* buffer, const u32& buffer_size, LPCSTR file_name);
	bool m_last_save_ok = true;

public:
	IC CALifeStorageManager(xrServer* server, LPCSTR section);
	virtual ~CALifeStorageManager();
	bool load(LPCSTR save_name = 0);
	// False when the save could not be written.
	bool save(LPCSTR save_name = 0, bool update_name = true);
	void save(NET_Packet& net_packet);
	// Opens the file a save of this name is written to (created, its room on
	// the disk reserved) and keeps it for that save: for a save with its own
	// preparation (a level change), so nothing is prepared for a save that
	// cannot be written and nothing can fail to open after preparing. False
	// when it cannot be written. The next save takes it (and drops it if it
	// is for another name).
	bool prepare_save(LPCSTR save_name);
	// Whether the last save asked for was written (a save request sent to the
	// server is handled before Level().Send returns in single player).
	bool last_save_ok() const { return m_last_save_ok; }
};

#include "alife_storage_manager_inline.h"
