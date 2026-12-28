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

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <vector>

using namespace swr;

namespace {

const int Width = 64;
const int Height = 64;

// Identical to BlockRasterizerTest::renderReference: the ground truth for
// coverage is the per-pixel edge test at pixel centers over the triangle
// bounding box. Block mode matches this by construction; this test checks
// whether RasterMode::Span does, and whether Span and Block agree.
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

struct TrackingPixelShader : public PixelShaderBase<TrackingPixelShader> {
	static std::vector<uint8_t> framebuffer;
	static std::atomic<int> spanCalls;
	static std::atomic<int> spanPixels;

	static void reset()
	{
		framebuffer.assign(Width * Height, 0);
		spanCalls = 0;
		spanPixels = 0;
	}

	// Shadow the base drawSpan to count span invocations, then delegate.
	static void drawSpan(const TriangleEquations &eqn, int x, int y, int x2)
	{
		++spanCalls;
		spanPixels += std::max(0, x2 - x);
		PixelShaderBase<TrackingPixelShader>::drawSpan(eqn, x, y, x2);
	}

	static void drawPixel(const PixelData &p)
	{
		if (p.x >= 0 && p.x < Width && p.y >= 0 && p.y < Height)
			framebuffer[p.y * Width + p.x] = 1;
	}
};

std::vector<uint8_t> TrackingPixelShader::framebuffer;
std::atomic<int> TrackingPixelShader::spanCalls = 0;
std::atomic<int> TrackingPixelShader::spanPixels = 0;

int gSpanCalls = 0;
int gSpanPixels = 0;

RasterizerVertex makeVertex(float x, float y)
{
	RasterizerVertex v{};
	v.x = x;
	v.y = y;
	v.z = 0.0f;
	v.w = 1.0f;
	return v;
}

// Classifies every pixel where the two framebuffers differ. With tie-aligned
// span bounds (Rasterizer::drawAlignedSpan), Span must match Reference and
// Block exactly, so ANY diff fails the test; the classes are diagnostic:
//  - boundary: pixel center lies exactly on an edge (ev == 0).
//  - rounding: center within 1e-3 of an edge but not exactly on it.
//  - real: differing pixel far from any edge.
struct DiffCounters {
	int total = 0;
	int boundary = 0;
	int rounding = 0;
	int real = 0;

	void add(const DiffCounters &o)
	{
		total += o.total;
		boundary += o.boundary;
		rounding += o.rounding;
		real += o.real;
	}
};

DiffCounters compareFramebuffers(
	const std::vector<uint8_t> &ref,
	const std::vector<uint8_t> &got,
	const TriangleEquations &eqn,
	int maxExamples)
{
	DiffCounters c;
	int examples = 0;
	for (int i = 0; i < Width * Height; ++i) {
		if (ref[i] == got[i])
			continue;
		++c.total;

		int x = i % Width;
		int y = i / Width;
		float ev0 = eqn.e0.evaluate(x + 0.5f, y + 0.5f);
		float ev1 = eqn.e1.evaluate(x + 0.5f, y + 0.5f);
		float ev2 = eqn.e2.evaluate(x + 0.5f, y + 0.5f);
		float minAbs = std::min(std::abs(ev0), std::min(std::abs(ev1), std::abs(ev2)));

		if (ev0 == 0.0f || ev1 == 0.0f || ev2 == 0.0f)
			++c.boundary;
		else if (minAbs < 1e-3f)
			++c.rounding;
		else
			++c.real;

		if (examples < maxExamples) {
			++examples;
			std::printf("  example pixel (%d,%d): ref=%d got=%d ev=(%.6f, %.6f, %.6f) tie=(%d, %d, %d)\n",
				x, y, ref[i], got[i], ev0, ev1, ev2, eqn.e0.tie, eqn.e1.tie, eqn.e2.tie);
		}
	}
	return c;
}

// Runs one triangle through RasterMode::Span and RasterMode::Block, compares
// both against the shared reference, and accumulates the diff classification.
// Fails (returns false) on any diff: tie-aligned span bounds make Span match
// Reference and Block exactly, so boundary/rounding/real all count as failures.
bool runCase(
	const char *name,
	const RasterizerVertex &v0,
	const RasterizerVertex &v1,
	const RasterizerVertex &v2,
	DiffCounters &accSpanVsRef,
	DiffCounters &accSpanVsBlock,
	bool printExamples)
{
	TriangleEquations eqn(v0, v1, v2, 0, 0);

	std::vector<uint8_t> ref;
	renderReference(v0, v1, v2, ref);

	Rasterizer span;
	span.setScissorRect(0, 0, Width, Height);
	span.setRasterMode(RasterMode::Span);
	span.setPixelShader<TrackingPixelShader>();
	TrackingPixelShader::reset();
	span.drawTriangle(v0, v1, v2);
	std::vector<uint8_t> fbSpan = TrackingPixelShader::framebuffer;

	gSpanCalls += TrackingPixelShader::spanCalls;
	gSpanPixels += TrackingPixelShader::spanPixels;

	Rasterizer block;
	block.setScissorRect(0, 0, Width, Height);
	block.setRasterMode(RasterMode::Block);
	block.setPixelShader<TrackingPixelShader>();
	TrackingPixelShader::reset();
	block.drawTriangle(v0, v1, v2);
	std::vector<uint8_t> fbBlock = TrackingPixelShader::framebuffer;

	DiffCounters a = compareFramebuffers(ref, fbSpan, eqn, printExamples ? 3 : 0);
	DiffCounters b = compareFramebuffers(fbBlock, fbSpan, eqn, printExamples ? 3 : 0);
	accSpanVsRef.add(a);
	accSpanVsBlock.add(b);

	int refCount = 0;
	int spanCount = 0;
	int blockCount = 0;
	for (int i = 0; i < Width * Height; ++i) {
		refCount += ref[i];
		spanCount += fbSpan[i];
		blockCount += fbBlock[i];
	}

	bool fail = a.total != 0 || b.total != 0;
	if (fail) {
		std::printf("%s [%s]: ref=%d span=%d block=%d | span-vs-ref: total=%d boundary=%d rounding=%d real=%d | span-vs-block: total=%d boundary=%d rounding=%d real=%d\n",
			"FAIL", name, refCount, spanCount, blockCount,
			a.total, a.boundary, a.rounding, a.real,
			b.total, b.boundary, b.rounding, b.real);
	}
	return !fail;
}

} // namespace

int main()
{
	bool ok = true;

	// Case 1: Triangle (1,1), (3,3), (1,6) — integer coordinates; edge y=x has
	// tie=false, so pixel centers exactly on it must be excluded (tie-aligned
	// span drops them instead of including them).
	DiffCounters d1Ref, d1Block;
	ok &= runCase("single_block", makeVertex(1.0f, 1.0f), makeVertex(3.0f, 3.0f), makeVertex(1.0f, 6.0f), d1Ref, d1Block, true);

	// Case 2: Pixel (0,1) center lies exactly on the edge (0,0)->(1,1) with
	// tie=true: tie-aligned span extends left to include it. Pixel (0,0) also
	// exercises the floor-based top-flat loop bound of case 3.
	DiffCounters d2Ref, d2Block;
	ok &= runCase("tie_true_left_edge", makeVertex(0.0f, 0.0f), makeVertex(1.0f, 0.0f), makeVertex(1.0f, 3.0f), d2Ref, d2Block, true);

	// Case 3: Top edge lies at y=0: the floor-based top-flat loop bound must
	// rasterize scanline 0 (pixel center y=0.5); truncation used to drop it.
	DiffCounters d3Ref, d3Block;
	ok &= runCase("top_row_drop", makeVertex(0.0f, 0.0f), makeVertex(1.0f, 0.0f), makeVertex(0.0f, 2.0f), d3Ref, d3Block, true);

	// Case 4: Large triangle with non-boundary-hit geometry; expect agreement.
	DiffCounters d4Ref, d4Block;
	ok &= runCase("large_triangle", makeVertex(32.0f, 2.0f), makeVertex(60.0f, 58.0f), makeVertex(4.0f, 58.0f), d4Ref, d4Block, true);

	// Case 5: Deterministic sweep of sub-block triangles inside [1, 6]^2
	// (same LCG stream as BlockRasterizerTest for identical coverage).
	uint32_t state = 42u;
	auto nextFloat = [&](float lo, float hi) {
		state = state * 1664525u + 1013904223u;
		return lo + (float)(state >> 8) / (float)(1u << 24) * (hi - lo);
	};

	DiffCounters subRef, subBlock;
	int subFails = 0;
	for (int i = 0; i < 4000; ++i) {
		RasterizerVertex v0 = makeVertex(nextFloat(1.0f, 6.0f), nextFloat(1.0f, 6.0f));
		RasterizerVertex v1 = makeVertex(nextFloat(1.0f, 6.0f), nextFloat(1.0f, 6.0f));
		RasterizerVertex v2 = makeVertex(nextFloat(1.0f, 6.0f), nextFloat(1.0f, 6.0f));
		TriangleEquations eqn(v0, v1, v2, 0, 0);
		if (eqn.area2 <= 0)
			continue;
		if (!runCase("sub_block_sweep", v0, v1, v2, subRef, subBlock, false)) {
			++subFails;
			if (subFails >= 5)
				break;
		}
	}
	if (subFails > 0)
		ok = false;

	// Case 6: General triangle sweep over [0, 63]^2.
	DiffCounters fullRef, fullBlock;
	int sweepFails = 0;
	for (int i = 0; i < 2000; ++i) {
		RasterizerVertex v0 = makeVertex(nextFloat(0.0f, 63.0f), nextFloat(0.0f, 63.0f));
		RasterizerVertex v1 = makeVertex(nextFloat(0.0f, 63.0f), nextFloat(0.0f, 63.0f));
		RasterizerVertex v2 = makeVertex(nextFloat(0.0f, 63.0f), nextFloat(0.0f, 63.0f));
		TriangleEquations eqn(v0, v1, v2, 0, 0);
		if (eqn.area2 <= 0)
			continue;
		if (!runCase("full_sweep", v0, v1, v2, fullRef, fullBlock, false)) {
			++sweepFails;
			if (sweepFails >= 5)
				break;
		}
	}
	if (sweepFails > 0)
		ok = false;

	std::printf("Summary: spanCalls=%d spanPixels=%d subFails=%d sweepFails=%d\n",
		gSpanCalls, gSpanPixels, subFails, sweepFails);
	std::printf("span-vs-ref:   total=%d boundary=%d rounding=%d real=%d\n",
		d1Ref.total + d2Ref.total + d3Ref.total + d4Ref.total + subRef.total + fullRef.total,
		d1Ref.boundary + d2Ref.boundary + d3Ref.boundary + d4Ref.boundary + subRef.boundary + fullRef.boundary,
		d1Ref.rounding + d2Ref.rounding + d3Ref.rounding + d4Ref.rounding + subRef.rounding + fullRef.rounding,
		d1Ref.real + d2Ref.real + d3Ref.real + d4Ref.real + subRef.real + fullRef.real);
	std::printf("span-vs-block: total=%d boundary=%d rounding=%d real=%d\n",
		d1Block.total + d2Block.total + d3Block.total + d4Block.total + subBlock.total + fullBlock.total,
		d1Block.boundary + d2Block.boundary + d3Block.boundary + d4Block.boundary + subBlock.boundary + fullBlock.boundary,
		d1Block.rounding + d2Block.rounding + d3Block.rounding + d4Block.rounding + subBlock.rounding + fullBlock.rounding,
		d1Block.real + d2Block.real + d3Block.real + d4Block.real + subBlock.real + fullBlock.real);

	if (!ok) {
		std::printf("FAIL: SpanRasterizerTest found coverage differences\n");
		return 1;
	}

	std::printf("PASS: SpanRasterizerTest (Span matches Reference and Block exactly)\n");
	return 0;
}