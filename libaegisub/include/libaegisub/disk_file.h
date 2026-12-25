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

/// @file disk_file.h
/// @brief Reading and replacing a file which other programs also change

#pragma once

#include <libaegisub/fs.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace agi::disk_file {

/// What can be checked without reading the file
struct Stamp {
	std::filesystem::file_time_type time;
	uintmax_t size = 0;
	bool operator==(Stamp const&) const = default;
};

/// Identifies the contents of a file at some point
struct Version {
	Stamp stamp;
	uint64_t hash = 0;

	/// Are the contents the same, even if the file was written again?
	bool SameContents(Version const& other) const {
		return hash == other.hash && stamp.size == other.stamp.size;
	}
};

struct Contents {
	Version version;
	std::string data;
};

/// A hash which stays the same between runs
uint64_t Hash(std::string_view data);

/// Get the time and size of a file
/// @return Empty if the file doesn't exist but its folder does
/// @throws agi::fs::FileSystemError if the file can't be reached
std::optional<Stamp> GetStamp(fs::path const& file);

/// Read a file without stopping other programs from writing to it
/// @return Empty if the file doesn't exist but its folder does
/// @throws agi::fs::FileSystemError if the file can't be read or something keeps writing to it
std::optional<Contents> Read(fs::path const& file);

enum class SaveResult {
	/// The file has the new contents
	Saved,
	/// The file doesn't have the expected contents, so it was left alone
	Changed,
	/// The file no longer exists, so it was left alone
	Missing,
	/// Another program has the file open, so it could not be replaced
	Busy
};

/// Replace a file, but only if no other program has changed it
/// @param file File to replace
/// @param data New contents
/// @param[in,out] version Contents which the file should have, or empty to always replace it. Set to the new version if the file was saved.
/// @param abandoned Checked just before replacing the file. Return true to leave the file alone.
/// @throws agi::fs::FileSystemError if the new contents can't be written or the file can't be reached
SaveResult Save(fs::path const& file, std::string_view data, std::optional<Version>& version, std::function<bool()> const& abandoned = {});

}
