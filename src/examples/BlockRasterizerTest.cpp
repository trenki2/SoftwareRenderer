/*
MIT License

Copyright (c) 2017-2020 Markus Trenkwalder

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/

#include "Rasterizer.h"

#include <atomic>
#include <cstdio>
#include <cstdint>
#include <vector>

using namespace swr;

namespace {

const int Width = 64;
const int Height = 64;

bool isCornerRejected(const TriangleEquations &eqn, int x, int y)
{
	float s = BlockSize - 1;
	EdgeData e00; e00.init(eqn, x + 0.5f, y + 0.5f);
	EdgeData e01 = e00; e01.stepY(eqn, s);
	EdgeData e10 = e00; e10.stepX(eqn, s);
	EdgeData e11 = e01; e11.stepX(eqn, s);

	bool out0 = !eqn.e0.test(e00.ev0) && !eqn.e0.test(e01.ev0) && !eqn.e0.test(e10.ev0) && !eqn.e0.test(e11.ev0);
	bool out1 = !eqn.e1.test(e00.ev1) && !eqn.e1.test(e01.ev1) && !eqn.e1.test(e10.ev1) && !eqn.e1.test(e11.ev1);
	bool out2 = !eqn.e2.test(e00.ev2) && !eqn.e2.test(e01.ev2) && !eqn.e2.test(e10.ev2) && !eqn.e2.test(e11.ev2);
	return out0 || out1 || out2;
}

bool isAllCornersInside(const TriangleEquations &eqn, int x, int y)
{
	float s = BlockSize - 1;
	EdgeData e00; e00.init(eqn, x + 0.5f, y + 0.5f);
	EdgeData e01 = e00; e01.stepY(eqn, s);
	EdgeData e10 = e00; e10.stepX(eqn, s);
	EdgeData e11 = e01; e11.stepX(eqn, s);

	return e00.test(eqn) && e01.test(eqn) && e10.test(eqn) && e11.test(eqn);
}

struct TrackingPixelShader : public PixelShaderBase<TrackingPixelShader> {
	static std::vector<uint8_t> framebuffer;
	static std::atomic<int> fullBlockCalls;
	static std::atomic<int> partialBlockCalls;
	static std::atomic<int> cornerRejectedDispatched;
	static std::atomic<int> badFullBlockCalls;

	static void reset()
	{
		framebuffer.assign(Width * Height, 0);
		fullBlockCalls = 0;
		partialBlockCalls = 0;
		cornerRejectedDispatched = 0;
		badFullBlockCalls = 0;
	}

	template <bool TestEdges>
	static void drawBlock(const TriangleEquations &eqn, int x, int y)
	{
		if (TestEdges) {
			++partialBlockCalls;
			if (isCornerRejected(eqn, x, y))
				++cornerRejectedDispatched;
		} else {
			++fullBlockCalls;
			if (!isAllCornersInside(eqn, x, y))
				++badFullBlockCalls;
		}

		PixelShaderBase<TrackingPixelShader>::template drawBlock<TestEdges>(eqn, x, y);
	}

	static void drawPixel(const PixelData &p)
	{
		if (p.x >= 0 && p.x < Width && p.y >= 0 && p.y < Height)
			framebuffer[p.y * Width + p.x] = 1;
	}
};

std::vector<uint8_t> TrackingPixelShader::framebuffer;
std::atomic<int> TrackingPixelShader::fullBlockCalls = 0;
std::atomic<int> TrackingPixelShader::partialBlockCalls = 0;
std::atomic<int> TrackingPixelShader::cornerRejectedDispatched = 0;
std::atomic<int> TrackingPixelShader::badFullBlockCalls = 0;

RasterizerVertex makeVertex(float x, float y)
{
	RasterizerVertex v{};
	v.x = x;
	v.y = y;
	v.z = 0.0f;
	v.w = 1.0f;
	return v;
}

void renderReference(
	const RasterizerVertex &v0,
	const RasterizerVertex &v1,
	const RasterizerVertex &v2,
	std::vector<uint8_t> &out)
{
	out.assign(Width * Height, 0);
	TriangleEquations eqn(v0, v1, v2, 0, 0);
	if (eqn.area2 <= 0)
		return;

	int minX = std::max(0, (int)std::min(std::min(v0.x, v1.x), v2.x)) & ~(BlockSize - 1);
	int maxX = std::min(Width, (int)std::max(std::max(v0.x, v1.x), v2.x)) & ~(BlockSize - 1);
	int minY = std::max(0, (int)std::min(std::min(v0.y, v1.y), v2.y)) & ~(BlockSize - 1);
	int maxY = std::min(Height, (int)std::max(std::max(v0.y, v1.y), v2.y)) & ~(BlockSize - 1);

	for (int by = minY; by <= maxY; by += BlockSize) {
		for (int bx = minX; bx <= maxX; bx += BlockSize) {
			EdgeData eo;
			eo.init(eqn, bx + 0.5f, by + 0.5f);
			for (int yy = by; yy < by + BlockSize; ++yy) {
				EdgeData ei = eo;
				for (int xx = bx; xx < bx + BlockSize; ++xx) {
					if (ei.test(eqn) && xx >= 0 && xx < Width && yy >= 0 && yy < Height)
						out[yy * Width + xx] = 1;
					ei.stepX(eqn);
				}
				eo.stepY(eqn);
			}
		}
	}
}

bool checkCase(
	const char *name,
	const RasterizerVertex &v0,
	const RasterizerVertex &v1,
	const RasterizerVertex &v2,
	int *outFull = nullptr,
	int *outPartial = nullptr,
	int *outRejectedDispatched = nullptr,
	int *outBadFull = nullptr)
{
	Rasterizer r;
	r.setScissorRect(0, 0, Width, Height);
	r.setRasterMode(RasterMode::Block);
	r.setPixelShader<TrackingPixelShader>();

	TrackingPixelShader::reset();
	r.drawTriangle(v0, v1, v2);

	std::vector<uint8_t> ref;
	renderReference(v0, v1, v2, ref);

	int refCount = 0;
	int gotCount = 0;
	int diffCount = 0;
	for (int i = 0; i < Width * Height; ++i) {
		refCount += ref[i];
		gotCount += TrackingPixelShader::framebuffer[i];
		if (ref[i] != TrackingPixelShader::framebuffer[i])
			++diffCount;
	}

	if (outFull) *outFull += TrackingPixelShader::fullBlockCalls;
	if (outPartial) *outPartial += TrackingPixelShader::partialBlockCalls;
	if (outRejectedDispatched) *outRejectedDispatched += TrackingPixelShader::cornerRejectedDispatched;
	if (outBadFull) *outBadFull += TrackingPixelShader::badFullBlockCalls;

	if (diffCount != 0 || TrackingPixelShader::cornerRejectedDispatched != 0 || TrackingPixelShader::badFullBlockCalls != 0) {
		std::printf("FAIL [%s]: refPixels=%d blockPixels=%d diff=%d rejectedDispatched=%d badFull=%d\n",
			name, refCount, gotCount, diffCount,
			TrackingPixelShader::cornerRejectedDispatched.load(),
			TrackingPixelShader::badFullBlockCalls.load());
		return false;
	}
	return true;
}

} // namespace

int main()
{
	bool ok = true;

	// Regression 1: Triangle (1,1), (3,3), (1,6) lies inside block (0,0).
	// All four block corners pass exactly one edge: (1,0,0), (0,0,1), (0,1,0), (0,1,0).
	// Chained equality (a == b == c) evaluates to true for all four corners and drops the block.
	ok &= checkCase("dropped_single_block", makeVertex(1.0f, 1.0f), makeVertex(3.0f, 3.0f), makeVertex(1.0f, 6.0f));

	// Regression 2: Large triangle covering full interior blocks and empty bounding-box corners.
	int full = 0, partial = 0, rejectedDispatched = 0, badFull = 0;
	ok &= checkCase("large_triangle", makeVertex(32.0f, 2.0f), makeVertex(60.0f, 58.0f), makeVertex(4.0f, 58.0f),
		&full, &partial, &rejectedDispatched, &badFull);
	if (full == 0) {
		std::printf("FAIL [large_triangle]: expected full-block fast path hits, got 0\n");
		ok = false;
	}

	// Regression 3: Deterministic sweep of sub-block triangles inside [1, 6]^2.
	uint32_t state = 42u;
	auto nextFloat = [&](float lo, float hi) {
		state = state * 1664525u + 1013904223u;
		return lo + (float)(state >> 8) / (float)(1u << 24) * (hi - lo);
	};

	int subBlockFails = 0;
	for (int i = 0; i < 4000; ++i) {
		RasterizerVertex v0 = makeVertex(nextFloat(1.0f, 6.0f), nextFloat(1.0f, 6.0f));
		RasterizerVertex v1 = makeVertex(nextFloat(1.0f, 6.0f), nextFloat(1.0f, 6.0f));
		RasterizerVertex v2 = makeVertex(nextFloat(1.0f, 6.0f), nextFloat(1.0f, 6.0f));
		TriangleEquations eqn(v0, v1, v2, 0, 0);
		if (eqn.area2 <= 0)
			continue;
		if (!checkCase("sub_block_sweep", v0, v1, v2)) {
			++subBlockFails;
			if (subBlockFails >= 5)
				break;
		}
	}
	if (subBlockFails > 0)
		ok = false;

	// Regression 4: General triangle sweep verifying exact coverage, full-block fast path,
	// and that zero corner-rejected blocks are dispatched.
	int sweepFull = 0, sweepPartial = 0, sweepRejected = 0, sweepBadFull = 0;
	int sweepFails = 0;
	for (int i = 0; i < 2000; ++i) {
		RasterizerVertex v0 = makeVertex(nextFloat(0.0f, 63.0f), nextFloat(0.0f, 63.0f));
		RasterizerVertex v1 = makeVertex(nextFloat(0.0f, 63.0f), nextFloat(0.0f, 63.0f));
		RasterizerVertex v2 = makeVertex(nextFloat(0.0f, 63.0f), nextFloat(0.0f, 63.0f));
		TriangleEquations eqn(v0, v1, v2, 0, 0);
		if (eqn.area2 <= 0)
			continue;
		if (!checkCase("full_sweep", v0, v1, v2, &sweepFull, &sweepPartial, &sweepRejected, &sweepBadFull)) {
			++sweepFails;
			if (sweepFails >= 5)
				break;
		}
	}
	if (sweepFails > 0 || sweepRejected > 0 || sweepBadFull > 0)
		ok = false;

	std::printf("Summary: fullBlocks=%d partialBlocks=%d cornerRejectedDispatched=%d badFull=%d subBlockFails=%d sweepFails=%d\n",
		sweepFull, sweepPartial, sweepRejected, sweepBadFull, subBlockFails, sweepFails);

	if (!ok)
		return 1;

	std::printf("PASS: BlockRasterizerTest\n");
	return 0;
}
