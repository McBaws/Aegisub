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

#include <fstream>
#include <iterator>
#include <main.h>

#include <libaegisub/disk_file.h>

#ifdef _WIN32
#include <windows.h>
#endif

using namespace agi;
using namespace agi::disk_file;

namespace {
class lagi_disk_file : public libagi {
protected:
	fs::path path = "data/disk_file";

	void Write(const char *data) {
		std::ofstream(path, std::ios::binary) << data;
	}

	std::string OnDisk() {
		std::ifstream file(path, std::ios::binary);
		return {std::istreambuf_iterator<char>(file), {}};
	}

	std::optional<Version> Open() {
		return Read(path)->version;
	}

	void SetUp() override { Write("old"); }
	void TearDown() override {
		fs::Remove(path);
		// Nothing may be left behind next to the file
		for (auto const& file : std::filesystem::directory_iterator("data"))
			EXPECT_NE(".tmp", file.path().extension());
	}
};
}

TEST_F(lagi_disk_file, read) {
	auto contents = Read(path);
	ASSERT_TRUE(contents);
	EXPECT_EQ("old", contents->data);
	EXPECT_EQ(GetStamp(path), contents->version.stamp);
}

TEST_F(lagi_disk_file, missing_file) {
	EXPECT_FALSE(GetStamp("data/disk_file_missing"));
	EXPECT_FALSE(Read("data/disk_file_missing"));
	EXPECT_THROW(GetStamp("data/missing_folder/file"), fs::FileSystemError);
}

TEST_F(lagi_disk_file, save_unchanged_file) {
	auto version = Open();
	EXPECT_EQ(SaveResult::Saved, Save(path, "new", version));
	EXPECT_EQ("new", OnDisk());
	EXPECT_EQ(GetStamp(path), version->stamp);
	EXPECT_EQ(SaveResult::Saved, Save(path, "newer", version));
	EXPECT_EQ("newer", OnDisk());
}

TEST_F(lagi_disk_file, save_keeps_changes_by_other_programs) {
	auto version = Open();
	Write("other");
	EXPECT_EQ(SaveResult::Changed, Save(path, "new", version));
	EXPECT_EQ("other", OnDisk());

	// Also when Aegisub has nothing new to save
	EXPECT_EQ(SaveResult::Changed, Save(path, "old", version));
	EXPECT_EQ("other", OnDisk());

	version.reset();
	EXPECT_EQ(SaveResult::Saved, Save(path, "new", version));
	EXPECT_EQ("new", OnDisk());
}

TEST_F(lagi_disk_file, save_file_which_was_only_touched) {
	auto version = Open();
	std::filesystem::last_write_time(path, version->stamp.time + std::chrono::seconds(5));
	EXPECT_EQ(SaveResult::Saved, Save(path, "new", version));
	EXPECT_EQ("new", OnDisk());
}

TEST_F(lagi_disk_file, save_does_not_recreate_deleted_file) {
	auto version = Open();
	fs::Remove(path);
	EXPECT_EQ(SaveResult::Missing, Save(path, "new", version));
	EXPECT_FALSE(fs::FileExists(path));

	version.reset();
	EXPECT_EQ(SaveResult::Saved, Save(path, "new", version));
	EXPECT_EQ("new", OnDisk());
}

TEST_F(lagi_disk_file, abandoned_save_leaves_file_alone) {
	auto version = Open();
	Save(path, "new", version, [] { return true; });
	EXPECT_EQ("old", OnDisk());
}

TEST_F(lagi_disk_file, change_while_writing_new_contents) {
	auto version = Open();
	auto change_file = [&] { Write("other"); return false; };
#ifdef _WIN32
	// The rename fails while the file is open, and must not be retried blindly
	HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
	EXPECT_EQ(SaveResult::Changed, Save(path, "new", version, change_file));
	CloseHandle(handle);
	EXPECT_EQ("other", OnDisk());

	handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
	version = Open();
	EXPECT_EQ(SaveResult::Busy, Save(path, "new", version));
	CloseHandle(handle);
	EXPECT_EQ("other", OnDisk());
#else
	(void)change_file;
#endif
}

TEST_F(lagi_disk_file, sees_changes_while_file_is_open) {
	auto version = Open();
	std::ofstream file(path, std::ios::binary);
	file << "longer than before" << std::flush;
	EXPECT_NE(version->stamp, GetStamp(path));
	EXPECT_EQ("longer than before", Read(path)->data);
}
