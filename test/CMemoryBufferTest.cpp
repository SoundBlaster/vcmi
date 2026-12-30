/*
 * CMemoryBufferTest.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */

#include "StdInc.h"
#include "../lib/filesystem/CMemoryBuffer.h"
#include "../lib/filesystem/CMemoryStream.h"

struct CMemoryBufferTest : testing::Test
{
	CMemoryBuffer subject;
};


TEST_F(CMemoryBufferTest, empty)
{
	EXPECT_EQ(subject.tell(), 0);
	EXPECT_EQ(subject.getSize(), 0);
	si32 dummy = 1337;
	auto ret = subject.read((ui8 *)&dummy, sizeof(si32));
	EXPECT_EQ(ret, 0);
	EXPECT_EQ(dummy, 1337);
	EXPECT_EQ(subject.tell(), 0);
}

TEST_F(CMemoryBufferTest, write)
{
	const si32 initial = 1337;

	subject.write((const ui8 *)&initial, sizeof(si32));

	EXPECT_EQ(subject.tell(), 4);
	subject.seek(0);
	EXPECT_EQ(subject.tell(), 0);

	si32 current = 0;
	auto ret = subject.read((ui8 *)&current, sizeof(si32));
	EXPECT_EQ(ret, sizeof(si32));
	EXPECT_EQ(current, initial);
	EXPECT_EQ(subject.tell(), 4);
}

TEST(CMemoryStreamTest, AbsoluteSeeksAndRelativeSkips)
{
	const std::array<ui8, 4> bytes{1, 2, 3, 4};
	CMemoryStream stream(bytes.data(), bytes.size());
	EXPECT_EQ(stream.seek(3), 3);
	EXPECT_EQ(stream.seek(1), 1);
	EXPECT_EQ(stream.seek(1), 1);
	EXPECT_EQ(stream.seek(-1), -1);
	EXPECT_EQ(stream.tell(), 1);
	EXPECT_EQ(stream.skip(5), 3);
	EXPECT_EQ(stream.skip(-1), -1);
	EXPECT_EQ(stream.tell(), 3);
	EXPECT_EQ(stream.skip(-5), -3);
	EXPECT_EQ(stream.tell(), 0);
	EXPECT_EQ(stream.seek(8), 4);
}

TEST(CMemoryStreamTest, ShortReadStopsAtEndAndAllowsRewind)
{
	const std::array<ui8, 3> bytes{10, 20, 30};
	CMemoryStream stream(bytes.data(), bytes.size());
	std::array<ui8, 3> output{};
	ASSERT_EQ(stream.seek(2), 2);
	EXPECT_EQ(stream.read(output.data(), output.size()), 1);
	EXPECT_EQ(output.front(), 30);
	EXPECT_EQ(output.back(), 0);
	ASSERT_EQ(stream.tell(), stream.getSize());
	EXPECT_EQ(stream.read(output.data(), output.size()), 0);
	EXPECT_EQ(stream.tell(), stream.getSize());
	ASSERT_EQ(stream.seek(0), 0);
	EXPECT_EQ(stream.read(output.data(), output.size()), 3);
	EXPECT_EQ(output, bytes);
}
