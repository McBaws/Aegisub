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

#include <libaegisub/fs.h>
#include <libaegisub/io.h>

namespace {
std::string read(const char *path) {
	std::ifstream file(path, std::ios::binary);
	return {std::istreambuf_iterator<char>(file), {}};
}
}

TEST(lagi_io, save_replaces_file) {
	const char *path = "data/io_save_replaces_file";
	{ agi::io::Save(path).Get() << "old"; }
	{ agi::io::Save(path).Get() << "new"; }
	EXPECT_EQ("new", read(path));
	agi::fs::Remove(path);
}

TEST(lagi_io, failed_save_keeps_old_file) {
	const char *path = "data/io_failed_save_keeps_old_file";
	{ agi::io::Save(path).Get() << "old"; }

	EXPECT_THROW({
		agi::io::Save save(path);
		save.Get() << "ne";
		save.Get().setstate(std::ios::badbit);
	}, agi::fs::FileSystemError);
	EXPECT_EQ("old", read(path));
	agi::fs::Remove(path);
}
