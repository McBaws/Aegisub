// Copyright (c) 2026, Aegisub contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.
//
// THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
// WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
// MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
// ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
// WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
// ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
// OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
//
// Aegisub Project http://www.aegisub.org/

/// @file replaced_versions.h
/// @brief Copies of versions of a script which were replaced by another version

#pragma once

#include <libaegisub/fs.h>

#include <string>
#include <vector>
#include <wx/datetime.h>

namespace replaced_versions {

struct Version {
	agi::fs::path path;
	wxDateTime date;
	/// Did this version come from another program?
	bool from_disk;
};

/// Matches all copies of all scripts
extern const char *const wildcard;

/// Get the copies of a script, newest first
std::vector<Version> List(agi::fs::path const& folder, agi::fs::path const& script);

/// Split the name of a copy into the script's name and the rest
/// @return Is this the name of a copy?
bool ParseName(std::string const& name, std::string& script_name, Version& version);

/// Create an empty file to write a copy to
/// @param extension Including the dot
agi::fs::path Create(agi::fs::path const& folder, agi::fs::path const& script, bool from_disk, std::string const& extension);

}
