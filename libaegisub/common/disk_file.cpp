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

#include "libaegisub/disk_file.h"

#include "libaegisub/util.h"

#include <fstream>
#include <iterator>
#include <random>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace agi::disk_file {
namespace {
namespace sfs = std::filesystem;

[[noreturn]] void fail(const char *action, fs::path const& file, std::error_code ec) {
	throw fs::FileSystemUnknownError(std::string(action) + " " + file.string() + ": " + ec.message());
}

/// Read the whole file, returning false if it doesn't exist
bool read_all(fs::path const& file, std::string& data) {
	data.clear();
#ifdef _WIN32
	// Anything less than sharing everything makes writes by other programs fail
	HANDLE handle = CreateFileW(file.c_str(), GENERIC_READ,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
		OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
	if (handle == INVALID_HANDLE_VALUE) {
		auto error = GetLastError();
		if (error == ERROR_FILE_NOT_FOUND) return false;
		fail("Failed to read", file, std::error_code(error, std::system_category()));
	}

	LARGE_INTEGER size;
	size_t used = 0;
	data.resize(GetFileSizeEx(handle, &size) ? size.QuadPart + 1 : 1 << 16);
	for (;;) {
		if (used == data.size())
			data.resize(data.size() * 2);
		DWORD read = 0;
		if (!ReadFile(handle, &data[used], (DWORD)std::min<size_t>(data.size() - used, 1 << 24), &read, nullptr)) {
			auto error = GetLastError();
			CloseHandle(handle);
			fail("Failed to read", file, std::error_code(error, std::system_category()));
		}
		if (!read) break;
		used += read;
	}
	CloseHandle(handle);
	data.resize(used);
#else
	std::ifstream stream(file, std::ios::binary);
	if (!stream) {
		if (!GetStamp(file)) return false;
		fail("Failed to read", file, std::make_error_code(std::errc::permission_denied));
	}
	data.assign(std::istreambuf_iterator<char>(stream), {});
	if (stream.bad())
		fail("Failed to read", file, std::make_error_code(std::errc::io_error));
#endif
	return true;
}

/// Deletes the file unless it has been moved elsewhere
struct TempFile {
	fs::path path;
	~TempFile() {
		std::error_code ec;
		if (!path.empty()) sfs::remove(path, ec);
	}
};
}

uint64_t Hash(std::string_view data) {
	uint64_t hash = 0xcbf29ce484222325;
	for (unsigned char c : data)
		hash = (hash ^ c) * 0x100000001b3;
	return hash;
}

std::optional<Stamp> GetStamp(fs::path const& file) {
	std::error_code ec;
	sfs::directory_entry entry(file, ec);
	Stamp stamp;
	if (!ec) stamp.time = entry.last_write_time(ec);
	if (!ec) stamp.size = entry.file_size(ec);
	if (!ec) return stamp;

	std::error_code folder_error;
	if (ec == std::errc::no_such_file_or_directory && sfs::is_directory(file.parent_path(), folder_error))
		return {};
	fail("Failed to access", file, ec);
}

std::optional<Contents> Read(fs::path const& file) {
	Contents contents;
	for (int i = 0; i < 3; ++i) {
		auto before = GetStamp(file);
		if (!before || !read_all(file, contents.data)) return {};
		if (GetStamp(file) == before && before->size == contents.data.size()) {
			contents.version = Version{*before, Hash(contents.data)};
			return contents;
		}
		util::sleep_for(100);
	}
	throw fs::FileSystemUnknownError("Another program is still writing to " + file.string());
}

SaveResult Save(fs::path const& file, std::string_view data, std::optional<Version>& version, std::function<bool()> const& abandoned) {
	// Replace what a link points to rather than the link
	fs::path target = file;
	std::error_code ec;
	if (sfs::is_symlink(sfs::symlink_status(file, ec))) {
		auto resolved = sfs::weakly_canonical(file, ec);
		if (!ec) target = fs::path(resolved);
	}

	Version saved;
	saved.hash = Hash(data);
	saved.stamp.size = data.size();
	bool already_saved = version && version->SameContents(saved);

	// Do this before checking the file, as it can take seconds on network drives
	TempFile temp;
	if (!already_saved) {
		temp.path = target.string() + "." + std::to_string(std::random_device{}()) + ".tmp";
		std::ofstream stream(temp.path, std::ios::binary);
		if (!stream)
			throw fs::WriteDenied(target);
		stream.write(data.data(), data.size());
		stream.close();
		if (!stream)
			throw fs::FileSystemUnknownError("Failed to write " + target.string() + ". The disk may be full.");

		// Checking the file after replacing it could find a newer version from
		// another program instead
		auto stamp = GetStamp(temp.path);
		if (!stamp || stamp->size != data.size())
			throw fs::FileSystemUnknownError("Failed to write " + target.string() + ". The disk may be full.");
		saved.stamp = *stamp;
	}

	for (int i = 0; ; ++i) {
		if (version) {
			auto stamp = GetStamp(target);
			if (!stamp) return SaveResult::Missing;
			if (*stamp != version->stamp) {
				auto contents = Read(target);
				if (!contents) return SaveResult::Missing;
				if (!contents->version.SameContents(*version)) return SaveResult::Changed;
				version = contents->version;
			}
			if (already_saved) return SaveResult::Saved;
		}

		if (abandoned && abandoned()) return SaveResult::Busy;

		sfs::rename(temp.path, target, ec);
		if (!ec) {
			temp.path.clear();
			version = saved;
			return SaveResult::Saved;
		}

		// Usually another program or a virus scanner which has the file open.
		// It may also have changed the file, so check that again.
		if (i == 3) return SaveResult::Busy;
		util::sleep_for(500);
	}
}

}
