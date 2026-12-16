#pragma once
// The motion files one motion reference of a skeleton model (its
// OGF_S_MOTION_REFS or OGF_S_MOTION_REFS2 entry) resolves to, in load order:
// a wildcard set ("anims\*.omf") lists the matching files of $game_meshes$
// and $level$; any other reference is that one file with ".omf" added, and
// the stalker animations take every modded_stalker_animations file after.
// CKinematicsAnimated::Load loads exactly these, and VR's measurement cache
// stamps exactly these (VrModelStamp), so a matching animation added or
// replaced is seen by both. Names are relative to $level$ / $game_meshes$.
#include <cstdio>
#include <cstring>

// The rule alone (engine-free, unit tested): list(mask, with_level, on_file)
// calls on_file for each file matching mask in $game_meshes$ (and $level$
// when with_level), in name order, each once.
template <typename List, typename OnFile>
void ResolveMotionRef(const char* ref, List&& list, OnFile&& on_file)
{
	if (!ref || !*ref) return;
	if (std::strstr(ref, "\\*.omf"))
	{
		list(ref, true, on_file);
		return;
	}
	char name[520];
	std::snprintf(name, sizeof(name), "%s.omf", ref);
	on_file(static_cast<const char*>(name));
	if (std::strstr(name, "stalker_animation.omf"))
		list("actors\\modded_stalker_animations\\*.omf", false, on_file);
}

#ifndef MOTION_REFS_RULE_ONLY
// The files, from the game's file system.
template <typename OnFile>
void ForEachMotionFile(LPCSTR ref, OnFile&& on_file)
{
	ResolveMotionRef(ref, [](const char* mask, bool with_level, OnFile& emit)
	{
		FS_FileSet files;
		FS.file_list(files, "$game_meshes$", FS_ListFiles, mask);
		if (with_level) FS.file_list(files, "$level$", FS_ListFiles, mask);
		for (const FS_File& file : files)
			emit(file.name.c_str());
	}, on_file);
}
#endif
