/*
 * CMemoryStream.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "CMemoryStream.h"

CMemoryStream::CMemoryStream(const ui8 * data, si64 size) :
	data(data), size(size), position(0)
{

}

si64 CMemoryStream::read(ui8 * data, si64 size)
{
	const si64 toRead = std::min(this->size - position, size);
	if(toRead <= 0)
		return 0;
	std::copy_n(this->data + position, toRead, data);
	position += toRead;
	return toRead;
}

si64 CMemoryStream::seek(si64 position)
{
	if(position < 0)
		return -1;
	this->position = std::min(position, size);
	return this->position;
}

si64 CMemoryStream::tell()
{
	return this->position;
}

si64 CMemoryStream::skip(si64 delta)
{
	const si64 skipped = std::clamp(delta, -position, size - position);
	position += skipped;
	return skipped;
}

si64 CMemoryStream::getSize()
{
	return size;
}
