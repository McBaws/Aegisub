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

#include "replaced_versions.h"

#include "compat.h"

#include <libaegisub/disk_file.h>
#include <libaegisub/format.h>

#include <algorithm>
#include <cstdio>

namespace {
const char date_format[] = "%Y-%m-%d-%H-%M-%S";
const char aegisub_suffix[] = ".AEGISUB.REPLACED.";
const char disk_suffix[] = ".DISK.REPLACED.";

/// Identifies the script by its path, so that scripts which have the same name
/// but are in different folders aren't mixed up
std::string name_prefix(agi::fs::path const& script) {
	std::error_code ec;
	auto absolute = std::filesystem::absolute(script, ec);
	auto path = agi::fs::path(ec ? script : agi::fs::path(absolute)).lexically_normal().make_preferred().string();
#ifdef _WIN32
	path = from_wx(to_wx(path).Lower());
#endif
	return agi::format("%s.%08x.", script.filename().string(), (uint32_t)agi::disk_file::Hash(path));
}

/// Create a file, failing if there already is one
bool create_new(agi::fs::path const& path) {
#ifdef _WIN32
	FILE *file = _wfopen(path.c_str(), L"wbx");
#else
	FILE *file = fopen(path.c_str(), "wbx");
#endif
	if (file) fclose(file);
	return !!file;
}
}

namespace replaced_versions {
const char *const wildcard = "*.REPLACED.*";

bool ParseName(std::string const& name, std::string& script_name, Version& version) {
	version.from_disk = false;
	auto suffix = name.rfind(aegisub_suffix);
	if (suffix == std::string::npos) {
		version.from_disk = true;
		suffix = name.rfind(disk_suffix);
	}
	// <script name>.<hash>.<date><suffix>
	const size_t hash_length = 8, date_length = 19;
	if (suffix == std::string::npos || suffix < hash_length + date_length + 2)
		return false;

	auto date = suffix - date_length;
	if (name[date - 1] != '.' || name[date - hash_length - 2] != '.')
		return false;
	script_name = name.substr(0, date - hash_length - 2);

	wxString::const_iterator end;
	return version.date.ParseFormat(to_wx(name.substr(date, date_length)), date_format, &end);
}

std::vector<Version> List(agi::fs::path const& folder, agi::fs::path const& script) {
	std::vector<Version> versions;
	auto prefix = name_prefix(script);
	try {
		for (auto const& name : agi::fs::DirectoryIterator(folder, wildcard)) {
			Version version;
			std::string script_name;
			if (!name.starts_with(prefix) || !ParseName(name, script_name, version)) continue;
			version.path = folder / name;
			// Empty if it's still being written or that failed
			std::error_code ec;
			if (std::filesystem::file_size(version.path, ec) && !ec)
				versions.push_back(std::move(version));
		}
	}
	catch (agi::Exception const&) { }

	std::sort(versions.begin(), versions.end(), [](Version const& a, Version const& b) { return a.date > b.date; });
	return versions;
}

agi::fs::path Create(agi::fs::path const& folder, agi::fs::path const& script, bool from_disk, std::string const& extension) {
	agi::fs::CreateDirectory(folder);
	auto prefix = name_prefix(script);
	auto date = wxDateTime::Now();
	for (int i = 0; i < 100; ++i) {
		auto path = folder / (prefix + from_wx(date.Format(date_format)) + (from_disk ? ".DISK.REPLACED" : ".AEGISUB.REPLACED") + extension);
		if (create_new(path)) return path;
		if (!agi::fs::Exists(path)) throw agi::fs::WriteDenied(path);
		date += wxTimeSpan::Second();
	}
	throw agi::fs::WriteDenied(folder);
}
}
