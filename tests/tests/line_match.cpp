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

#include <main.h>

#include <libaegisub/line_match.h>

using lines = std::vector<std::string>;
using rows = std::vector<int>;

TEST(lagi_line_match, unchanged) {
	EXPECT_EQ((rows{0, 1, 2}), agi::MatchLines({"a", "b", "c"}, {"a", "b", "c"}));
	EXPECT_EQ(rows{}, agi::MatchLines({"a"}, {}));
	EXPECT_EQ((rows{-1, -1}), agi::MatchLines({}, {"a", "b"}));
}

TEST(lagi_line_match, added_and_removed) {
	EXPECT_EQ((rows{-1, 0, 1, -1, 2, -1}), agi::MatchLines({"a", "b", "c"}, {"x", "a", "b", "y", "c", "z"}));
	EXPECT_EQ((rows{1, 3}), agi::MatchLines({"a", "b", "c", "d", "e"}, {"b", "d"}));
	EXPECT_EQ((rows{0, 1, 3, -1}), agi::MatchLines({"a", "b", "c", "d"}, {"x", "b", "d", "y"}));
}

TEST(lagi_line_match, changed) {
	EXPECT_EQ((rows{0, 1, 2}), agi::MatchLines({"a", "b", "c"}, {"a", "x", "c"}));
	EXPECT_EQ((rows{-1, 0, 1, 2}), agi::MatchLines({"a", "b", "c"}, {"x", "a", "y", "c"}));
	EXPECT_EQ((rows{0, 1}), agi::MatchLines({"a", "b"}, {"x", "y"}));
}

TEST(lagi_line_match, changed_next_to_added) {
	lines from = {"start", "0:01,first line", "0:02,second line", "end"};
	EXPECT_EQ((rows{0, -1, 1, 2, 3}), agi::MatchLines(from, {"start", "0:00,something new", "0:01,first line!", "0:02,second line!", "end"}));
	EXPECT_EQ((rows{0, 2, 3}), agi::MatchLines(from, {"start", "0:02,second lines", "end"}));
}

TEST(lagi_line_match, repeated_lines) {
	EXPECT_EQ((rows{-1, 0, 1, 2, 3, 4}), agi::MatchLines({"", "a", "", "", "b"}, {"x", "", "a", "", "", "b"}));
	EXPECT_EQ((rows{0, 1, 2, 3, 4, 5}), agi::MatchLines({"p", "", "a", "", "b", "q"}, {"x", "", "a", "", "b", "y"}));
	EXPECT_EQ((rows{0, 1, 2, -1, 3}), agi::MatchLines({"a", "", "b", "c"}, {"a", "", "b", "", "c"}));
}

TEST(lagi_line_match, moved) {
	EXPECT_EQ((rows{2, 0, 1}), agi::MatchLines({"a", "b", "c"}, {"c", "a", "b"}));
}

TEST(lagi_line_match, each_line_matches_once) {
	EXPECT_EQ((rows{0, 1, -1, -1}), agi::MatchLines({"a", "a"}, {"a", "a", "a", "a"}));
}
