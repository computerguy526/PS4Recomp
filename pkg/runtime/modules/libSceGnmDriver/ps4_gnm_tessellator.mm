// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
//
// Compute tessellator (see ps4_gnm_tessellator.h).
//
// The kernel source below is a port to the Metal Shading Language of CHWTessellator from
// Microsoft's "D3D11 Fixed Function Tessellator Reference" (tessellator.cpp / tessellator.hpp in
// https://github.com/microsoft/DirectX-Specs, d3d/archive/images/d3d11), which is distributed under
// the following license:
//
//   The MIT License (MIT)
//   Copyright (c) Microsoft Corporation
//
//   Permission is hereby granted, free of charge, to any person obtaining a copy of this software and
//   associated documentation files (the "Software"), to deal in the Software without restriction,
//   including without limitation the rights to use, copy, modify, merge, publish, distribute,
//   sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is
//   furnished to do so, subject to the following conditions:
//
//   The above copyright notice and this permission notice shall be included in all copies or
//   substantial portions of the Software.
//
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT
//   NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
//   NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
//   DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT
//   OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
//
// Changes from the reference: tri and quad domains only (Metal cannot run isoline domain shaders);
// no XBox 360 split mode and no in-order line list output; points and indices go to device
// buffers at per-patch bases (a null buffer only counts); a point carries w (1 - u - v for
// triangles) and its patch index.

#include "ps4_gnm_tessellator.h"

#include <cctype>
#include <cstdio>
#include <vector>

namespace ps4gnm_tess {

// The tessellator itself (namespace-free text; KernelSource and MeshSource put it in namespace ps4tess)
static const char* const kCore = R"MSL(
typedef uint FXP; // fixed point number, 15.16

#define MIN_ODD_TESSELLATION_FACTOR 1
#define MAX_ODD_TESSELLATION_FACTOR 63
#define MIN_EVEN_TESSELLATION_FACTOR 2
#define MAX_EVEN_TESSELLATION_FACTOR 64

#define PARTITIONING_INTEGER 0
#define PARTITIONING_POW2 1
#define PARTITIONING_FRACTIONAL_ODD 2
#define PARTITIONING_FRACTIONAL_EVEN 3

#define OUTPUT_POINT 0
#define OUTPUT_TRIANGLE_CW 2
#define OUTPUT_TRIANGLE_CCW 3

#define PARITY_EVEN 0
#define PARITY_ODD 1

#define DOMAIN_TRI 0
#define DOMAIN_QUAD 1

#define FXP_FRACTION_BITS 16
#define FXP_FRACTION_MASK 0x0000ffffu
#define FXP_INTEGER_MASK 0x7fff0000u
#define FXP_ONE (1u << FXP_FRACTION_BITS)
#define FXP_ONE_THIRD 0x00005555u
#define FXP_TWO_THIRDS 0x0000aaaau
#define FXP_ONE_HALF 0x00008000u

#define EPSILON 0.0000152587890625f // 2^(-16), min positive fixed point fraction
#define MIN_ODD_TESSFACTOR_PLUS_HALF_EPSILON (MIN_ODD_TESSELLATION_FACTOR + EPSILON / 2)

#define U 0
#define V 1
#define Ueq0 0
#define Veq0 1
#define Weq0 2
#define Ueq1 2
#define Veq1 3
#define QUAD_AXES 2
#define QUAD_EDGES 4
#define TRI_EDGES 3

#define DIAGONALS_INSIDE_TO_OUTSIDE 0
#define DIAGONALS_INSIDE_TO_OUTSIDE_EXCEPT_MIDDLE 1
#define DIAGONALS_MIRRORED 2

constant FXP s_fixedReciprocal[65] = {
    0xffffffff, // 1/0 is the first entry (unused)
    0x10000, 0x8000, 0x5555, 0x4000, 0x3333, 0x2aab, 0x2492, 0x2000, 0x1c72, 0x199a, 0x1746, 0x1555,
    0x13b1, 0x1249, 0x1111, 0x1000, 0xf0f, 0xe39, 0xd79, 0xccd, 0xc31, 0xba3, 0xb21, 0xaab,
    0xa3d, 0x9d9, 0x97b, 0x925, 0x8d4, 0x889, 0x842, 0x800, 0x7c2, 0x788, 0x750, 0x71c,
    0x6eb, 0x6bd, 0x690, 0x666, 0x63e, 0x618, 0x5f4, 0x5d1, 0x5b0, 0x591, 0x572, 0x555,
    0x539, 0x51f, 0x505, 0x4ec, 0x4d5, 0x4be, 0x4a8, 0x492, 0x47e, 0x46a, 0x457, 0x444,
    0x432, 0x421, 0x410, 0x400, // 1/64 is the last entry
};

// Ruler function vertex split order of a half edge (supports odd TessFactor up to 65 and even
// up to 64), and loop bounds for each half TessFactor.
constant int finalPointPositionTable[33] = {0,  32, 16, 8,  17, 4,  18, 9,  19, 2,  20,
                                            10, 21, 5,  22, 11, 23, 1,  24, 12, 25, 6,
                                            26, 13, 27, 3,  28, 14, 29, 7,  30, 15, 31};
constant int loopStart[33] = {1, 1, 17, 9, 9, 5, 5, 5, 5, 3, 3, 3, 3, 3, 3, 3, 3,
                              2, 2, 2,  2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2};
constant int loopEnd[33] = {0,  0,  17, 17, 25, 25, 25, 25, 29, 29, 29, 29, 29, 29, 29, 29, 31,
                            31, 31, 31, 31, 31, 31, 31, 31, 31, 31, 31, 31, 31, 31, 31, 32};

// ---- D3D compliant float math
static bool isNaN(float a) {
    const uint u = as_type<uint>(a);
    return ((u & 0x7f800000u) == 0x7f800000u) && (u & 0x007fffffu);
}
static float flushDenorm(float a) {
    const int b = as_type<int>(a) & 0x7fffffff; // fabs()
    if (b < 0x00800000) return as_type<float>(as_type<int>(a) & int(0x80000000u));
    return a;
}
// IEEE754R min / max
static float d3dMin(float a, float b) {
    const float _a = flushDenorm(a), _b = flushDenorm(b);
    if (isNaN(_b)) return a;
    if ((_a == 0) && (_b == 0)) return (as_type<uint>(_a) & 0x80000000u) ? a : b;
    return _a < _b ? a : b;
}
static float d3dMax(float a, float b) {
    const float _a = flushDenorm(a), _b = flushDenorm(b);
    if (isNaN(_b)) return a;
    if ((_a == 0) && (_b == 0)) return (as_type<uint>(_b) & 0x80000000u) ? a : b;
    return _a >= _b ? a : b;
}

// floatToIDotF<15, 16, unsigned> of the reference
static FXP floatToFixed(float input) {
    const int maxPosValueFloat = (127 + 15) << 23; // 2^15 - 2^-16 rounds up to 2^15
    int output = as_type<int>(input);
    const int unbiasedExponent = ((output & 0x7f800000) >> 23) - 127;
    const int isNegative = output & int(0x80000000u);
    if (unbiasedExponent == 128 && (output & 0x007fffff)) {
        output = 0; // nan converts to 0
    } else if (!isNegative && output >= maxPosValueFloat) {
        output = -1; // ~0: the largest value
    } else if (isNegative) {
        output = 0; // the most negative value of an unsigned format
    } else if (unbiasedExponent < -16 - 1) {
        output = 0; // too small
    } else {
        output = (output & 0x007fffff) | 0x00800000; // mantissa with the hidden bit
        const int extraBits = 23 - 16 - unbiasedExponent;
        if (extraBits >= 0) {
            const int LSB = 1 << extraBits; // last bit being kept
            const int extraBitsMask = LSB - 1;
            const int roundBias = LSB >> 1;
            if ((output & LSB) || (output & extraBitsMask) > roundBias) output += roundBias;
            output >>= extraBits;
        } else {
            output <<= -extraBits;
        }
    }
    return as_type<FXP>(output);
}
static float fixedToFloat(FXP input) {
    return float(input >> FXP_FRACTION_BITS) + float(input & FXP_FRACTION_MASK) / float(1 << FXP_FRACTION_BITS);
}
static bool isEven(float input) { return (int(input) & 1) ? false : true; }
static FXP fxpCeil(FXP input) {
    if (input & FXP_FRACTION_MASK) return (input & FXP_INTEGER_MASK) + FXP_ONE;
    return input;
}
static FXP fxpFloor(FXP input) { return input & FXP_INTEGER_MASK; }
static int RemoveMSB(int val) {
    int check;
    if (val <= 0x0000ffff) check = (val <= 0x000000ff) ? 0x00000080 : 0x00008000;
    else check = (val <= 0x00ffffff) ? 0x00800000 : int(0x80000000u);
    for (int i = 0; i < 8; i++, check >>= 1)
        if (val & check) return (val & ~check);
    return 0;
}

struct TessFactorContext {
    FXP fxpInvNumSegmentsOnFloorTessFactor;
    FXP fxpInvNumSegmentsOnCeilTessFactor;
    FXP fxpHalfTessFactorFraction;
    int numHalfTessFactorPoints;
    int splitPointOnFloorHalfTessFactor;
};

struct ProcessedTri {
    FXP outsideTessFactor[TRI_EDGES];
    FXP insideTessFactor;
    int outsideTessFactorParity[TRI_EDGES];
    int insideTessFactorParity;
    TessFactorContext outsideTessFactorCtx[TRI_EDGES];
    TessFactorContext insideTessFactorCtx;
    bool bJustDoMinimumTessFactor;
    bool bPatchCulled;
    int numPointsForOutsideEdge[TRI_EDGES];
    int numPointsForInsideTessFactor;
    int insideEdgePointBaseOffset;
};

struct ProcessedQuad {
    FXP outsideTessFactor[QUAD_EDGES];
    FXP insideTessFactor[QUAD_AXES];
    int outsideTessFactorParity[QUAD_EDGES];
    int insideTessFactorParity[QUAD_AXES];
    TessFactorContext outsideTessFactorCtx[QUAD_EDGES];
    TessFactorContext insideTessFactorCtx[QUAD_AXES];
    bool bJustDoMinimumTessFactor;
    bool bPatchCulled;
    int numPointsForOutsideEdge[QUAD_EDGES];
    int numPointsForInsideTessFactor[QUAD_AXES];
    int insideEdgePointBaseOffset;
};

struct IndexPatchContext {
    int insidePointIndexDeltaToRealValue;
    int insidePointIndexBadValue;
    int insidePointIndexReplacementValue;
    int outsidePointIndexPatchBase;
    int outsidePointIndexDeltaToRealValue;
    int outsidePointIndexBadValue;
    int outsidePointIndexReplacementValue;
};

struct IndexPatchContext2 {
    int baseIndexToInvert;
    int indexInversionEndPoint;
    int cornerCaseBadValue;
    int cornerCaseReplacementValue;
};

// CHWTessellator. points / indices null: count only (m_NumPoints / m_NumIndices).
struct Tessellator {
    int m_parity;
    int m_originalParity;
    int m_partitioning;
    int m_originalPartitioning;
    int m_outputPrimitive;
    int m_domain;
    int m_NumPoints;
    int m_NumIndices;
    bool m_bUsingPatchedIndices;
    bool m_bUsingPatchedIndices2;
    IndexPatchContext m_IndexPatchContext;
    IndexPatchContext2 m_IndexPatchContext2;
    device float4* m_points;
    device uint* m_indices;
    uint m_pointBase;
    uint m_indexBase;
    uint m_patch;
    // Mesh tessellator (MeshSource). The connectivity is a sequence of units, one stitch each (an
    // edge of a ring, the center). m_unitMod 0: every unit is stitched (the compute kernels).
    // m_unitMod > 0: only units u with u % m_unitMod == m_unitRem whose triangles overlap the kept
    // index storage offsets [m_idxLo, m_idxHi), which DefineIndex writes to m_tgIndices[offset - m_idxLo]
    // (point indices of the patch). m_unitMod < 0: no stitch, the units are packed into mesh
    // threadgroups (Pack; the first triangle of each threadgroup goes to m_tgIndices[n], n < m_idxHi),
    // and with m_devIdx every unit is also stitched, its point indices (of the patch) to m_devIdx
    // (the object stage's pre-stitch).
    threadgroup ushort* m_tgIndices;
    device ushort* m_devIdx;
    int m_idxLo;
    int m_idxHi;
    int m_unit;
    int m_unitMod;
    int m_unitRem;
    int m_stepMod; // StitchRegular: its steps s % m_stepMod == m_stepRem only (0: all)
    int m_stepRem;
    int m_packMaxV;
    int m_packMaxP;
    int m_packT;
    int m_packV;
    int m_packGroups;

    void Init(int partitioning, int outputPrimitive, int domain) {
        m_partitioning = partitioning;
        m_originalPartitioning = partitioning;
        m_parity = PARITY_EVEN; // integer partitioning sets the parity per TessFactor
        if (partitioning == PARTITIONING_FRACTIONAL_ODD) m_parity = PARITY_ODD;
        else if (partitioning == PARTITIONING_FRACTIONAL_EVEN) m_parity = PARITY_EVEN;
        m_originalParity = m_parity;
        m_outputPrimitive = outputPrimitive;
        m_domain = domain;
        m_NumPoints = 0;
        m_NumIndices = 0;
        m_bUsingPatchedIndices = false;
        m_bUsingPatchedIndices2 = false;
        m_tgIndices = nullptr;
        m_devIdx = nullptr;
        m_idxLo = 0;
        m_idxHi = 0;
        m_unit = 0;
        m_unitMod = 0;
        m_unitRem = 0;
        m_stepMod = 0;
        m_stepRem = 0;
        m_packMaxV = 0;
        m_packMaxP = 0;
        m_packT = 0;
        m_packV = 0;
        m_packGroups = 0;
    }

    // Before each unit's stitch (m_NumIndices: the unit's first index storage offset): whether to
    // stitch it (see m_unitMod).
    // shared: a StitchRegular unit, whose steps the threads share (m_stepMod) instead of one thread
    // stitching all of it.
    bool WantUnit(int numTriangles, bool shared = false) {
        const int u = m_unit++;
        m_stepMod = 0;
        if (m_unitMod == 0) return true;
        if (m_unitMod < 0) {
            Pack(numTriangles);
            return m_devIdx != nullptr;
        }
        if (shared) {
            m_stepMod = m_unitMod;
            m_stepRem = m_unitRem;
        } else if (u % m_unitMod != m_unitRem) {
            return false;
        }
        return m_NumIndices < m_idxHi && m_NumIndices + 3 * numTriangles > m_idxLo;
    }

    // Greedy packing of the units' triangles into mesh threadgroups of at most m_packMaxP triangles
    // and m_packMaxV vertices. A stitch's run of t consecutive triangles uses at most t + 2 points
    // (each triangle after the first shares an edge with the one before), so a threadgroup is
    // charged t + 2 vertices per unit (or part of one) it holds.
    void Pack(int numTriangles) {
        int t = m_NumIndices / 3;
        int remaining = numTriangles;
        while (remaining > 0) {
            const int roomT = m_packMaxP - m_packT;
            const int roomV = m_packMaxV - m_packV - 2;
            if (roomT <= 0 || roomV <= 0) {
                m_packT = 0;
                m_packV = 0;
                continue;
            }
            if (m_packT == 0) {
                if (m_tgIndices && m_packGroups < m_idxHi) m_tgIndices[m_packGroups] = ushort(t);
                m_packGroups++;
            }
            const int take = min(remaining, min(roomT, roomV));
            m_packT += take;
            m_packV += take + 2;
            remaining -= take;
            t += take;
        }
    }

    bool Odd() const { return m_parity == PARITY_ODD; }
    void SetTessellationParity(int parity) { m_parity = parity; }
    bool HWIntegerPartitioning() const {
        return m_partitioning == PARTITIONING_INTEGER || m_partitioning == PARTITIONING_POW2;
    }
    void SetUsingPatchedIndices(bool b) { m_bUsingPatchedIndices = b; }
    void SetUsingPatchedIndices2(bool b) { m_bUsingPatchedIndices2 = b; }

    void DefinePoint(FXP fxpU, FXP fxpV, int pointStorageOffset) {
        if (!m_points) return;
        const float u = fixedToFloat(fxpU), v = fixedToFloat(fxpV);
        const float w = m_domain == DOMAIN_TRI ? 1.0f - u - v : 0.0f;
        m_points[m_pointBase + uint(pointStorageOffset)] = float4(u, v, w, as_type<float>(m_patch));
    }

    int PatchIndexValue(int index) const {
        if (m_bUsingPatchedIndices) {
            if (index >= m_IndexPatchContext.outsidePointIndexPatchBase) {
                if (index == m_IndexPatchContext.outsidePointIndexBadValue)
                    index = m_IndexPatchContext.outsidePointIndexReplacementValue;
                else
                    index += m_IndexPatchContext.outsidePointIndexDeltaToRealValue;
            } else {
                if (index == m_IndexPatchContext.insidePointIndexBadValue)
                    index = m_IndexPatchContext.insidePointIndexReplacementValue;
                else
                    index += m_IndexPatchContext.insidePointIndexDeltaToRealValue;
            }
        } else if (m_bUsingPatchedIndices2) {
            if (index >= m_IndexPatchContext2.baseIndexToInvert) {
                if (index == m_IndexPatchContext2.cornerCaseBadValue)
                    index = m_IndexPatchContext2.cornerCaseReplacementValue;
                else
                    index = m_IndexPatchContext2.indexInversionEndPoint - index;
            } else if (index == m_IndexPatchContext2.cornerCaseBadValue) {
                index = m_IndexPatchContext2.cornerCaseReplacementValue;
            }
        }
        return index;
    }

    void DefineIndex(int index, int indexStorageOffset) {
        if (m_devIdx) {
            m_devIdx[indexStorageOffset] = ushort(PatchIndexValue(index));
            return;
        }
        if (m_tgIndices) {
            if (indexStorageOffset >= m_idxLo && indexStorageOffset < m_idxHi)
                m_tgIndices[indexStorageOffset - m_idxLo] = ushort(PatchIndexValue(index));
            return;
        }
        if (!m_indices) return;
        index = PatchIndexValue(index);
        m_indices[m_indexBase + uint(indexStorageOffset)] = m_pointBase + uint(index);
    }

    void DefineClockwiseTriangle(int index0, int index1, int index2, int indexStorageBaseOffset) {
        // inputs a clockwise triangle, stores a CW or CCW triangle depending on the state
        DefineIndex(index0, indexStorageBaseOffset);
        if (m_outputPrimitive == OUTPUT_TRIANGLE_CW) {
            DefineIndex(index1, indexStorageBaseOffset + 1);
            DefineIndex(index2, indexStorageBaseOffset + 2);
        } else {
            DefineIndex(index2, indexStorageBaseOffset + 1);
            DefineIndex(index1, indexStorageBaseOffset + 2);
        }
    }

    void DumpAllPoints() {
        for (int p = 0; p < m_NumPoints; p++) DefineIndex(p, m_NumIndices++);
    }

    int NumPointsForTessFactor(FXP fxpTessFactor) const {
        if (Odd()) return int((fxpCeil(FXP_ONE_HALF + (fxpTessFactor + 1 /*round*/) / 2) * 2) >> FXP_FRACTION_BITS);
        return int(((fxpCeil((fxpTessFactor + 1 /*round*/) / 2) * 2) >> FXP_FRACTION_BITS) + 1);
    }

    void ComputeTessFactorContext(FXP fxpTessFactor, thread TessFactorContext& ctx) const {
        FXP fxpHalfTessFactor = (fxpTessFactor + 1 /*round*/) / 2;
        // fxpHalfTessFactor == 1/2 if TessFactor is 1, but we're pretending we are even.
        if (Odd() || (fxpHalfTessFactor == FXP_ONE_HALF)) fxpHalfTessFactor += FXP_ONE_HALF;
        const FXP fxpFloorHalfTessFactor = fxpFloor(fxpHalfTessFactor);
        const FXP fxpCeilHalfTessFactor = fxpCeil(fxpHalfTessFactor);
        ctx.fxpHalfTessFactorFraction = fxpHalfTessFactor - fxpFloorHalfTessFactor;
        // for EVEN, we don't include the point always fixed at the midpoint of the TessFactor
        ctx.numHalfTessFactorPoints = int(fxpCeilHalfTessFactor >> FXP_FRACTION_BITS);
        if (fxpCeilHalfTessFactor == fxpFloorHalfTessFactor) {
            ctx.splitPointOnFloorHalfTessFactor = ctx.numHalfTessFactorPoints + 1; // ignored
        } else if (Odd()) {
            if (fxpFloorHalfTessFactor == FXP_ONE)
                ctx.splitPointOnFloorHalfTessFactor = 0;
            else
                ctx.splitPointOnFloorHalfTessFactor =
                    (RemoveMSB(int(fxpFloorHalfTessFactor >> FXP_FRACTION_BITS) - 1) << 1) + 1;
        } else {
            ctx.splitPointOnFloorHalfTessFactor = (RemoveMSB(int(fxpFloorHalfTessFactor >> FXP_FRACTION_BITS)) << 1) + 1;
        }
        int numFloorSegments = int((fxpFloorHalfTessFactor * 2) >> FXP_FRACTION_BITS);
        int numCeilSegments = int((fxpCeilHalfTessFactor * 2) >> FXP_FRACTION_BITS);
        if (Odd()) {
            numFloorSegments -= 1;
            numCeilSegments -= 1;
        }
        ctx.fxpInvNumSegmentsOnFloorTessFactor = s_fixedReciprocal[numFloorSegments];
        ctx.fxpInvNumSegmentsOnCeilTessFactor = s_fixedReciprocal[numCeilSegments];
    }

    FXP PlacePointIn1D(thread const TessFactorContext& ctx, int point) const {
        bool bFlip;
        if (point >= ctx.numHalfTessFactorPoints) {
            point = (ctx.numHalfTessFactorPoints << 1) - point;
            if (Odd()) point -= 1;
            bFlip = true;
        } else {
            bFlip = false;
        }
        if (point == ctx.numHalfTessFactorPoints) return FXP_ONE_HALF; // 16 bit fixed math can't reproduce 0.5
        const uint indexOnCeilHalfTessFactor = uint(point);
        uint indexOnFloorHalfTessFactor = indexOnCeilHalfTessFactor;
        if (point > ctx.splitPointOnFloorHalfTessFactor) indexOnFloorHalfTessFactor -= 1;
        const FXP fxpLocationOnFloorHalfTessFactor = indexOnFloorHalfTessFactor * ctx.fxpInvNumSegmentsOnFloorTessFactor;
        const FXP fxpLocationOnCeilHalfTessFactor = indexOnCeilHalfTessFactor * ctx.fxpInvNumSegmentsOnCeilTessFactor;
        FXP fxpLocation = fxpLocationOnFloorHalfTessFactor * (FXP_ONE - ctx.fxpHalfTessFactorFraction) +
                          fxpLocationOnCeilHalfTessFactor * (ctx.fxpHalfTessFactorFraction);
        fxpLocation = (fxpLocation + FXP_ONE_HALF /*round*/) >> FXP_FRACTION_BITS; // get back to n.16
        if (bFlip) fxpLocation = FXP_ONE - fxpLocation;
        return fxpLocation;
    }

    // The reference's StitchRegular, written as its steps (each step: two triangles, the inside and
    // outside points one further), so that a step is placed without the ones before it: with
    // m_stepMod > 0 only the steps s % m_stepMod == m_stepRem whose triangles reach [m_idxLo, m_idxHi)
    // are made (the mesh stage's threads share a long stitch), and the trapezoid's end triangles by
    // m_stepRem == 0. Same triangles at the same storage offsets as the reference's loops.
    // Step kinds: A (i, o, o+1) (i, o+1, i+1); B (o, o+1, i) (i, o+1, i+1); C (o, i+1, i) (o, o+1, i+1).
    void StitchStep(int kind, int i, int o, int base) {
        if (kind == 0) {
            DefineClockwiseTriangle(i, o, o + 1, base);
            DefineClockwiseTriangle(i, o + 1, i + 1, base + 3);
        } else if (kind == 1) {
            DefineClockwiseTriangle(o, o + 1, i, base);
            DefineClockwiseTriangle(i, o + 1, i + 1, base + 3);
        } else {
            DefineClockwiseTriangle(o, i + 1, i, base);
            DefineClockwiseTriangle(o, o + 1, i + 1, base + 3);
        }
    }

    void StitchRegular(bool bTrapezoid, int diagonals, int baseIndexOffset, int numInsideEdgePoints,
                       int insideEdgePointBaseOffset, int outsideEdgePointBaseOffset) {
        const int trap = bTrapezoid ? 1 : 0;
        const bool lead = m_stepMod <= 0 || m_stepRem == 0;
        if (bTrapezoid && lead)
            DefineClockwiseTriangle(outsideEdgePointBaseOffset, outsideEdgePointBaseOffset + 1, insideEdgePointBaseOffset,
                                    baseIndexOffset);
        // steps and where the kind changes: [0, k1) kindFirst, [k1, k2) kindMid, [k2, steps) kindLast
        int steps, k1, k2, kindFirst, kindMid, kindLast;
        if (diagonals == DIAGONALS_INSIDE_TO_OUTSIDE) {
            steps = max(numInsideEdgePoints - 1, 0);
            k1 = k2 = steps;
            kindFirst = kindMid = kindLast = 0;
        } else if (diagonals == DIAGONALS_INSIDE_TO_OUTSIDE_EXCEPT_MIDDLE) { // assumes ODD tessellation
            const int first = max(numInsideEdgePoints / 2 - 1, 0);
            steps = first + 1 + max(numInsideEdgePoints - (first + 2), 0);
            k1 = first;
            k2 = first + 1;
            kindFirst = 1;
            kindMid = 2;
            kindLast = 1;
        } else { // DIAGONALS_MIRRORED
            const int first = max(numInsideEdgePoints / 2, 0);
            steps = first + max(numInsideEdgePoints - 1 - first, 0);
            k1 = k2 = first;
            kindFirst = 2;
            kindMid = kindLast = 0;
        }
        const int base0 = baseIndexOffset + 3 * trap;
        int sLo = 0, sHi = steps, sStep = 1;
        if (m_stepMod > 0) {
            sLo = max((m_idxLo - base0) / 6, 0); // a step covers [base0 + 6s, base0 + 6s + 6)
            sHi = min((m_idxHi - base0 + 5) / 6, steps);
            sLo += ((m_stepRem - sLo) % m_stepMod + m_stepMod) % m_stepMod;
            sStep = m_stepMod;
        }
        for (int st = sLo; st < sHi; st += sStep) {
            const int kind = st < k1 ? kindFirst : st < k2 ? kindMid : kindLast;
            StitchStep(kind, insideEdgePointBaseOffset + st, outsideEdgePointBaseOffset + trap + st, base0 + 6 * st);
        }
        if (bTrapezoid && lead)
            DefineClockwiseTriangle(outsideEdgePointBaseOffset + trap + steps, outsideEdgePointBaseOffset + trap + steps + 1,
                                    insideEdgePointBaseOffset + steps, base0 + 6 * steps);
    }

    void StitchTransition(int baseIndexOffset, int insideEdgePointBaseOffset, int insideNumHalfTessFactorPoints,
                          int insideEdgeTessFactorParity, int outsideEdgePointBaseOffset,
                          int outsideNumHalfTessFactorPoints, int outsideTessFactorParity) {
        if (insideEdgeTessFactorParity == PARITY_ODD) insideNumHalfTessFactorPoints -= 1;
        if (outsideTessFactorParity == PARITY_ODD) outsideNumHalfTessFactorPoints -= 1;
        // Walk first half
        int outsidePoint = outsideEdgePointBaseOffset;
        int insidePoint = insideEdgePointBaseOffset;
        // iStart, iEnd are a small optimization so the loop below doesn't have to go from 0 up to 31
        const int iStart = min(loopStart[insideNumHalfTessFactorPoints], loopStart[outsideNumHalfTessFactorPoints]);
        const int iEnd = max(loopEnd[insideNumHalfTessFactorPoints], loopEnd[outsideNumHalfTessFactorPoints]);
        if (finalPointPositionTable[0] < outsideNumHalfTessFactorPoints) {
            // Advance outside (the loop below does not start at 0)
            DefineClockwiseTriangle(outsidePoint, outsidePoint + 1, insidePoint, baseIndexOffset);
            baseIndexOffset += 3;
            outsidePoint++;
        }
        for (int i = iStart; i <= iEnd; i++) {
            if (finalPointPositionTable[i] < insideNumHalfTessFactorPoints) {
                // Advance inside
                DefineClockwiseTriangle(insidePoint, outsidePoint, insidePoint + 1, baseIndexOffset);
                baseIndexOffset += 3;
                insidePoint++;
            }
            if (finalPointPositionTable[i] < outsideNumHalfTessFactorPoints) {
                // Advance outside
                DefineClockwiseTriangle(outsidePoint, outsidePoint + 1, insidePoint, baseIndexOffset);
                baseIndexOffset += 3;
                outsidePoint++;
            }
        }
        if ((insideEdgeTessFactorParity != outsideTessFactorParity) || (insideEdgeTessFactorParity == PARITY_ODD)) {
            if (insideEdgeTessFactorParity == outsideTessFactorParity) {
                // Quad in the middle
                DefineClockwiseTriangle(insidePoint, outsidePoint, insidePoint + 1, baseIndexOffset);
                baseIndexOffset += 3;
                DefineClockwiseTriangle(insidePoint + 1, outsidePoint, outsidePoint + 1, baseIndexOffset);
                baseIndexOffset += 3;
                insidePoint++;
                outsidePoint++;
            } else if (insideEdgeTessFactorParity == PARITY_EVEN) {
                // Triangle pointing inside
                DefineClockwiseTriangle(insidePoint, outsidePoint, outsidePoint + 1, baseIndexOffset);
                baseIndexOffset += 3;
                outsidePoint++;
            } else {
                // Triangle pointing outside
                DefineClockwiseTriangle(insidePoint, outsidePoint, insidePoint + 1, baseIndexOffset);
                baseIndexOffset += 3;
                insidePoint++;
            }
        }
        // Walk second half.
        for (int i = iEnd; i >= iStart; i--) {
            if (finalPointPositionTable[i] < outsideNumHalfTessFactorPoints) {
                // Advance outside
                DefineClockwiseTriangle(outsidePoint, outsidePoint + 1, insidePoint, baseIndexOffset);
                baseIndexOffset += 3;
                outsidePoint++;
            }
            if (finalPointPositionTable[i] < insideNumHalfTessFactorPoints) {
                // Advance inside
                DefineClockwiseTriangle(insidePoint, outsidePoint, insidePoint + 1, baseIndexOffset);
                baseIndexOffset += 3;
                insidePoint++;
            }
        }
        if (finalPointPositionTable[0] < outsideNumHalfTessFactorPoints) {
            DefineClockwiseTriangle(outsidePoint, outsidePoint + 1, insidePoint, baseIndexOffset);
            baseIndexOffset += 3;
            outsidePoint++;
        }
    }

    // The edge clamp bounds of the original partitioning.
    void Bounds(thread float& lowerBound, thread float& upperBound) const {
        switch (m_originalPartitioning) {
        case PARTITIONING_FRACTIONAL_EVEN:
            lowerBound = MIN_EVEN_TESSELLATION_FACTOR;
            upperBound = MAX_EVEN_TESSELLATION_FACTOR;
            break;
        case PARTITIONING_FRACTIONAL_ODD:
            lowerBound = MIN_ODD_TESSELLATION_FACTOR;
            upperBound = MAX_ODD_TESSELLATION_FACTOR;
            break;
        default: // integer or pow2
            lowerBound = MIN_ODD_TESSELLATION_FACTOR;
            upperBound = MAX_EVEN_TESSELLATION_FACTOR;
            break;
        }
    }

    // ---- quad domain
    void QuadProcessTessFactors(float tessFactor_Ueq0, float tessFactor_Veq0, float tessFactor_Ueq1,
                                float tessFactor_Veq1, float insideTessFactor_U, float insideTessFactor_V,
                                thread ProcessedQuad& pf) {
        // Is the patch culled? (NaN will pass)
        if (!(tessFactor_Ueq0 > 0) || !(tessFactor_Veq0 > 0) || !(tessFactor_Ueq1 > 0) || !(tessFactor_Veq1 > 0)) {
            pf.bPatchCulled = true;
            return;
        }
        pf.bPatchCulled = false;
        float lowerBound, upperBound;
        Bounds(lowerBound, upperBound);
        tessFactor_Ueq0 = d3dMin(upperBound, d3dMax(lowerBound, tessFactor_Ueq0));
        tessFactor_Veq0 = d3dMin(upperBound, d3dMax(lowerBound, tessFactor_Veq0));
        tessFactor_Ueq1 = d3dMin(upperBound, d3dMax(lowerBound, tessFactor_Ueq1));
        tessFactor_Veq1 = d3dMin(upperBound, d3dMax(lowerBound, tessFactor_Veq1));
        if (HWIntegerPartitioning()) {
            tessFactor_Ueq0 = ceil(tessFactor_Ueq0);
            tessFactor_Veq0 = ceil(tessFactor_Veq0);
            tessFactor_Ueq1 = ceil(tessFactor_Ueq1);
            tessFactor_Veq1 = ceil(tessFactor_Veq1);
        }
        // Clamp inside TessFactors
        if (m_originalPartitioning == PARTITIONING_FRACTIONAL_ODD) {
            // If any TessFactor will end up > 1 after floatToFixed conversion later,
            // then force the inside TessFactors to be > 1 so there is a picture frame.
            if ((tessFactor_Ueq0 > MIN_ODD_TESSFACTOR_PLUS_HALF_EPSILON) ||
                (tessFactor_Veq0 > MIN_ODD_TESSFACTOR_PLUS_HALF_EPSILON) ||
                (tessFactor_Ueq1 > MIN_ODD_TESSFACTOR_PLUS_HALF_EPSILON) ||
                (tessFactor_Veq1 > MIN_ODD_TESSFACTOR_PLUS_HALF_EPSILON) ||
                (insideTessFactor_U > MIN_ODD_TESSFACTOR_PLUS_HALF_EPSILON) ||
                (insideTessFactor_V > MIN_ODD_TESSFACTOR_PLUS_HALF_EPSILON))
                lowerBound = MIN_ODD_TESSELLATION_FACTOR + EPSILON; // Force picture frame
        }
        insideTessFactor_U = d3dMin(upperBound, d3dMax(lowerBound, insideTessFactor_U));
        insideTessFactor_V = d3dMin(upperBound, d3dMax(lowerBound, insideTessFactor_V));
        // Note the above clamps map NaN to lowerBound
        if (HWIntegerPartitioning()) {
            insideTessFactor_U = ceil(insideTessFactor_U);
            insideTessFactor_V = ceil(insideTessFactor_V);
        }
        m_NumPoints = 0;
        m_NumIndices = 0;
        const float outsideTessFactor[QUAD_EDGES] = {tessFactor_Ueq0, tessFactor_Veq0, tessFactor_Ueq1, tessFactor_Veq1};
        const float insideTessFactor[QUAD_AXES] = {insideTessFactor_U, insideTessFactor_V};
        if (HWIntegerPartitioning()) {
            for (int edge = 0; edge < QUAD_EDGES; edge++)
                pf.outsideTessFactorParity[edge] = isEven(outsideTessFactor[edge]) ? PARITY_EVEN : PARITY_ODD;
            for (int axis = 0; axis < QUAD_AXES; axis++)
                pf.insideTessFactorParity[axis] =
                    (isEven(insideTessFactor[axis]) || (1.0f == insideTessFactor[axis])) ? PARITY_EVEN : PARITY_ODD;
        } else {
            for (int edge = 0; edge < QUAD_EDGES; edge++) pf.outsideTessFactorParity[edge] = m_originalParity;
            pf.insideTessFactorParity[U] = pf.insideTessFactorParity[V] = m_originalParity;
        }
        for (int edge = 0; edge < QUAD_EDGES; edge++) pf.outsideTessFactor[edge] = floatToFixed(outsideTessFactor[edge]);
        for (int axis = 0; axis < QUAD_AXES; axis++) pf.insideTessFactor[axis] = floatToFixed(insideTessFactor[axis]);
        if (HWIntegerPartitioning() || Odd()) {
            // Special case if all TessFactors are 1
            if ((FXP_ONE == pf.insideTessFactor[U]) && (FXP_ONE == pf.insideTessFactor[V]) &&
                (FXP_ONE == pf.outsideTessFactor[Ueq0]) && (FXP_ONE == pf.outsideTessFactor[Veq0]) &&
                (FXP_ONE == pf.outsideTessFactor[Ueq1]) && (FXP_ONE == pf.outsideTessFactor[Veq1])) {
                pf.bJustDoMinimumTessFactor = true;
                return;
            }
        }
        pf.bJustDoMinimumTessFactor = false;
        for (int edge = 0; edge < QUAD_EDGES; edge++) {
            SetTessellationParity(pf.outsideTessFactorParity[edge]);
            ComputeTessFactorContext(pf.outsideTessFactor[edge], pf.outsideTessFactorCtx[edge]);
        }
        for (int axis = 0; axis < QUAD_AXES; axis++) {
            SetTessellationParity(pf.insideTessFactorParity[axis]);
            ComputeTessFactorContext(pf.insideTessFactor[axis], pf.insideTessFactorCtx[axis]);
        }
        // outside edge offsets and storage
        for (int edge = 0; edge < QUAD_EDGES; edge++) {
            SetTessellationParity(pf.outsideTessFactorParity[edge]);
            pf.numPointsForOutsideEdge[edge] = NumPointsForTessFactor(pf.outsideTessFactor[edge]);
            m_NumPoints += pf.numPointsForOutsideEdge[edge];
        }
        m_NumPoints -= 4;
        // inside edge offsets
        for (int axis = 0; axis < QUAD_AXES; axis++) {
            SetTessellationParity(pf.insideTessFactorParity[axis]);
            pf.numPointsForInsideTessFactor[axis] = NumPointsForTessFactor(pf.insideTessFactor[axis]);
            const int pointCountMin = (PARITY_ODD == pf.insideTessFactorParity[axis]) ? 4 : 3;
            // max() allows degenerate transition regions when inside TessFactor == 1
            pf.numPointsForInsideTessFactor[axis] = max(pointCountMin, pf.numPointsForInsideTessFactor[axis]);
        }
        pf.insideEdgePointBaseOffset = m_NumPoints;
        // inside storage, including interior edges above
        m_NumPoints += (pf.numPointsForInsideTessFactor[U] - 2) * (pf.numPointsForInsideTessFactor[V] - 2);
    }

    void QuadGeneratePoints(thread const ProcessedQuad& pf) {
        // Generate exterior ring edge points, clockwise from top-left
        int pointOffset = 0;
        for (int edge = 0; edge < QUAD_EDGES; edge++) {
            const int parity = edge & 0x1;
            const int startPoint = 0;
            const int endPoint = pf.numPointsForOutsideEdge[edge] - 1;
            for (int p = startPoint; p < endPoint; p++, pointOffset++) { // next edge starts with the end
                const int q = ((edge == 1) || (edge == 2)) ? p : endPoint - p; // reverse order
                SetTessellationParity(pf.outsideTessFactorParity[edge]);
                const FXP fxpParam = PlacePointIn1D(pf.outsideTessFactorCtx[edge], q);
                if (parity)
                    DefinePoint(fxpParam, (edge == 3) ? FXP_ONE : 0, pointOffset);
                else
                    DefinePoint((edge == 2) ? FXP_ONE : 0, fxpParam, pointOffset);
            }
        }
        // Generate interior ring points, clockwise from (U==0,V==1) (bottom-left) spiralling toward center
        const int startRing = 1;
        const int minNumPointsForTessFactor = min(pf.numPointsForInsideTessFactor[U], pf.numPointsForInsideTessFactor[V]);
        const int numRings = (minNumPointsForTessFactor >> 1); // for even tess we aren't counting center point here.
        for (int ring = startRing; ring < numRings; ring++) {
            const int startPoint = ring;
            const int endPoint[QUAD_AXES] = {pf.numPointsForInsideTessFactor[U] - 1 - startPoint,
                                             pf.numPointsForInsideTessFactor[V] - 1 - startPoint};
            for (int edge = 0; edge < QUAD_EDGES; edge++) {
                const int parity[QUAD_AXES] = {edge & 0x1, ((edge + 1) & 0x1)};
                const int perpendicularAxisPoint = (edge < 2) ? startPoint : endPoint[parity[0]];
                SetTessellationParity(pf.insideTessFactorParity[parity[0]]);
                const FXP fxpPerpParam = PlacePointIn1D(pf.insideTessFactorCtx[parity[0]], perpendicularAxisPoint);
                SetTessellationParity(pf.insideTessFactorParity[parity[1]]);
                for (int p = startPoint; p < endPoint[parity[1]]; p++, pointOffset++) { // next edge starts with the end
                    const int q = ((edge == 1) || (edge == 2)) ? p : endPoint[parity[1]] - (p - startPoint);
                    const FXP fxpParam = PlacePointIn1D(pf.insideTessFactorCtx[parity[1]], q);
                    if (parity[1])
                        DefinePoint(fxpPerpParam, fxpParam, pointOffset);
                    else
                        DefinePoint(fxpParam, fxpPerpParam, pointOffset);
                }
            }
        }
        // For even tessellation, the inner "ring" is degenerate - a row of points
        if ((pf.numPointsForInsideTessFactor[U] > pf.numPointsForInsideTessFactor[V]) &&
            (PARITY_EVEN == pf.insideTessFactorParity[V])) {
            const int startPoint = numRings;
            const int endPoint = pf.numPointsForInsideTessFactor[U] - 1 - startPoint;
            SetTessellationParity(pf.insideTessFactorParity[U]);
            for (int p = startPoint; p <= endPoint; p++, pointOffset++)
                DefinePoint(PlacePointIn1D(pf.insideTessFactorCtx[U], p), FXP_ONE_HALF /*middle*/, pointOffset);
        } else if ((pf.numPointsForInsideTessFactor[V] >= pf.numPointsForInsideTessFactor[U]) &&
                   (PARITY_EVEN == pf.insideTessFactorParity[U])) {
            const int startPoint = numRings;
            const int endPoint = pf.numPointsForInsideTessFactor[V] - 1 - startPoint;
            SetTessellationParity(pf.insideTessFactorParity[V]);
            for (int p = endPoint; p >= startPoint; p--, pointOffset++)
                DefinePoint(FXP_ONE_HALF /*middle*/, PlacePointIn1D(pf.insideTessFactorCtx[V], p), pointOffset);
        }
    }

    void QuadGenerateConnectivity(thread const ProcessedQuad& pf) {
        // Generate primitives for all the concentric rings, one side at a time for each ring
        const int startRing = 1;
        // +1 is so even tess includes the center point
        const int numPointRowsToCenter[QUAD_AXES] = {((pf.numPointsForInsideTessFactor[U] + 1) >> 1),
                                                     ((pf.numPointsForInsideTessFactor[V] + 1) >> 1)};
        const int numRings = min(numPointRowsToCenter[U], numPointRowsToCenter[V]);
        // Even partitioning causes degenerate row of points, which results in exceptions to the point
        // ordering conventions when travelling around the rings counterclockwise.
        const int degeneratePointRing[QUAD_AXES] = {
            (PARITY_EVEN == pf.insideTessFactorParity[V]) ? numPointRowsToCenter[V] - 1 : -1,
            (PARITY_EVEN == pf.insideTessFactorParity[U]) ? numPointRowsToCenter[U] - 1 : -1};
        thread const TessFactorContext* outsideTessFactorCtx[QUAD_EDGES] = {
            &pf.outsideTessFactorCtx[Ueq0], &pf.outsideTessFactorCtx[Veq0], &pf.outsideTessFactorCtx[Ueq1],
            &pf.outsideTessFactorCtx[Veq1]};
        int outsideTessFactorParity[QUAD_EDGES] = {pf.outsideTessFactorParity[Ueq0], pf.outsideTessFactorParity[Veq0],
                                                   pf.outsideTessFactorParity[Ueq1], pf.outsideTessFactorParity[Veq1]};
        int numPointsForOutsideEdge[QUAD_EDGES] = {pf.numPointsForOutsideEdge[Ueq0], pf.numPointsForOutsideEdge[Veq0],
                                                   pf.numPointsForOutsideEdge[Ueq1], pf.numPointsForOutsideEdge[Veq1]};
        int insideEdgePointBaseOffset = pf.insideEdgePointBaseOffset;
        int outsideEdgePointBaseOffset = 0;
        for (int ring = startRing; ring < numRings; ring++) {
            const int numPointsForInsideEdge[QUAD_AXES] = {pf.numPointsForInsideTessFactor[U] - 2 * ring,
                                                           pf.numPointsForInsideTessFactor[V] - 2 * ring};
            const int edge0InsidePointBaseOffset = insideEdgePointBaseOffset;
            const int edge0OutsidePointBaseOffset = outsideEdgePointBaseOffset;
            for (int edge = 0; edge < QUAD_EDGES; edge++) {
                const int parity = (edge + 1) & 0x1;
                const int numTriangles = numPointsForInsideEdge[parity] + numPointsForOutsideEdge[edge] - 2;
                int insideBaseOffset;
                int outsideBaseOffset;
                if (edge == 3) {
                    // Patch the indexing so Stitch() can think it sees 2 sequentially increasing rows of
                    // points, even though we have wrapped around to the end of the inner and outer ring's
                    // points, so the last point is really the first point for the ring.
                    if (ring == degeneratePointRing[parity]) {
                        m_IndexPatchContext2.baseIndexToInvert = insideEdgePointBaseOffset + 1;
                        m_IndexPatchContext2.cornerCaseBadValue = outsideEdgePointBaseOffset + numPointsForOutsideEdge[edge] - 1;
                        m_IndexPatchContext2.cornerCaseReplacementValue = edge0OutsidePointBaseOffset;
                        m_IndexPatchContext2.indexInversionEndPoint = (m_IndexPatchContext2.baseIndexToInvert << 1) - 1;
                        insideBaseOffset = m_IndexPatchContext2.baseIndexToInvert;
                        outsideBaseOffset = outsideEdgePointBaseOffset;
                        SetUsingPatchedIndices2(true);
                    } else {
                        m_IndexPatchContext.insidePointIndexDeltaToRealValue = insideEdgePointBaseOffset;
                        m_IndexPatchContext.insidePointIndexBadValue = numPointsForInsideEdge[parity] - 1;
                        m_IndexPatchContext.insidePointIndexReplacementValue = edge0InsidePointBaseOffset;
                        // past inside patched index range
                        m_IndexPatchContext.outsidePointIndexPatchBase = m_IndexPatchContext.insidePointIndexBadValue + 1;
                        m_IndexPatchContext.outsidePointIndexDeltaToRealValue =
                            outsideEdgePointBaseOffset - m_IndexPatchContext.outsidePointIndexPatchBase;
                        m_IndexPatchContext.outsidePointIndexBadValue =
                            m_IndexPatchContext.outsidePointIndexPatchBase + numPointsForOutsideEdge[edge] - 1;
                        m_IndexPatchContext.outsidePointIndexReplacementValue = edge0OutsidePointBaseOffset;
                        insideBaseOffset = 0;
                        outsideBaseOffset = m_IndexPatchContext.outsidePointIndexPatchBase;
                        SetUsingPatchedIndices(true);
                    }
                } else if ((edge == 2) && (ring == degeneratePointRing[parity])) {
                    m_IndexPatchContext2.baseIndexToInvert = insideEdgePointBaseOffset;
                    m_IndexPatchContext2.cornerCaseBadValue = -1;         // unused
                    m_IndexPatchContext2.cornerCaseReplacementValue = -1; // unused
                    m_IndexPatchContext2.indexInversionEndPoint = m_IndexPatchContext2.baseIndexToInvert << 1;
                    insideBaseOffset = m_IndexPatchContext2.baseIndexToInvert;
                    outsideBaseOffset = outsideEdgePointBaseOffset;
                    SetUsingPatchedIndices2(true);
                } else {
                    insideBaseOffset = insideEdgePointBaseOffset;
                    outsideBaseOffset = outsideEdgePointBaseOffset;
                }
                if (!WantUnit(numTriangles, ring != startRing)) {
                } else if (ring == startRing) {
                    StitchTransition(m_NumIndices, insideBaseOffset, pf.insideTessFactorCtx[parity].numHalfTessFactorPoints,
                                     pf.insideTessFactorParity[parity], outsideBaseOffset,
                                     outsideTessFactorCtx[edge]->numHalfTessFactorPoints, outsideTessFactorParity[edge]);
                } else {
                    StitchRegular(/*bTrapezoid*/ true, DIAGONALS_MIRRORED, m_NumIndices, numPointsForInsideEdge[parity],
                                  insideBaseOffset, outsideBaseOffset);
                }
                SetUsingPatchedIndices(false);
                SetUsingPatchedIndices2(false);
                m_NumIndices += numTriangles * 3;
                outsideEdgePointBaseOffset += numPointsForOutsideEdge[edge] - 1;
                if ((edge == 2) && (ring == degeneratePointRing[parity]))
                    insideEdgePointBaseOffset -= numPointsForInsideEdge[parity] - 1;
                else
                    insideEdgePointBaseOffset += numPointsForInsideEdge[parity] - 1;
                numPointsForOutsideEdge[edge] = numPointsForInsideEdge[parity];
            }
            if (startRing == ring) {
                for (int edge = 0; edge < QUAD_EDGES; edge++) {
                    outsideTessFactorCtx[edge] = &pf.insideTessFactorCtx[edge & 1];
                    outsideTessFactorParity[edge] = pf.insideTessFactorParity[edge & 1];
                }
            }
        }
        // Triangulate center - a row of quads if odd
        if ((pf.numPointsForInsideTessFactor[U] > pf.numPointsForInsideTessFactor[V]) &&
            (PARITY_ODD == pf.insideTessFactorParity[V])) {
            SetUsingPatchedIndices2(true);
            const int stripNumQuads =
                (((pf.numPointsForInsideTessFactor[U] >> 1) - (pf.numPointsForInsideTessFactor[V] >> 1)) << 1) +
                ((PARITY_EVEN == pf.insideTessFactorParity[U]) ? 2 : 1);
            m_IndexPatchContext2.baseIndexToInvert = outsideEdgePointBaseOffset + stripNumQuads + 2;
            m_IndexPatchContext2.cornerCaseBadValue = m_IndexPatchContext2.baseIndexToInvert;
            m_IndexPatchContext2.cornerCaseReplacementValue = outsideEdgePointBaseOffset;
            m_IndexPatchContext2.indexInversionEndPoint =
                m_IndexPatchContext2.baseIndexToInvert + m_IndexPatchContext2.baseIndexToInvert + stripNumQuads;
            if (WantUnit(stripNumQuads * 2, true))
                StitchRegular(/*bTrapezoid*/ false, DIAGONALS_INSIDE_TO_OUTSIDE, m_NumIndices, stripNumQuads + 1,
                              m_IndexPatchContext2.baseIndexToInvert, outsideEdgePointBaseOffset + 1);
            SetUsingPatchedIndices2(false);
            m_NumIndices += stripNumQuads * 6;
        } else if ((pf.numPointsForInsideTessFactor[V] >= pf.numPointsForInsideTessFactor[U]) &&
                   (PARITY_ODD == pf.insideTessFactorParity[U])) {
            SetUsingPatchedIndices2(true);
            const int stripNumQuads =
                (((pf.numPointsForInsideTessFactor[V] >> 1) - (pf.numPointsForInsideTessFactor[U] >> 1)) << 1) +
                ((PARITY_EVEN == pf.insideTessFactorParity[V]) ? 2 : 1);
            m_IndexPatchContext2.baseIndexToInvert = outsideEdgePointBaseOffset + stripNumQuads + 1;
            m_IndexPatchContext2.cornerCaseBadValue = -1; // unused
            m_IndexPatchContext2.indexInversionEndPoint =
                m_IndexPatchContext2.baseIndexToInvert + m_IndexPatchContext2.baseIndexToInvert + stripNumQuads;
            const int diag = (PARITY_EVEN == pf.insideTessFactorParity[V]) ? DIAGONALS_INSIDE_TO_OUTSIDE
                                                                            : DIAGONALS_INSIDE_TO_OUTSIDE_EXCEPT_MIDDLE;
            if (WantUnit(stripNumQuads * 2, true))
                StitchRegular(/*bTrapezoid*/ false, diag, m_NumIndices, stripNumQuads + 1,
                              m_IndexPatchContext2.baseIndexToInvert, outsideEdgePointBaseOffset);
            SetUsingPatchedIndices2(false);
            m_NumIndices += stripNumQuads * 6;
        }
    }

    void TessellateQuadDomain(float tessFactor_Ueq0, float tessFactor_Veq0, float tessFactor_Ueq1, float tessFactor_Veq1,
                              float insideTessFactor_U, float insideTessFactor_V) {
        ProcessedQuad pf;
        QuadProcessTessFactors(tessFactor_Ueq0, tessFactor_Veq0, tessFactor_Ueq1, tessFactor_Veq1, insideTessFactor_U,
                               insideTessFactor_V, pf);
        if (pf.bPatchCulled) {
            m_NumPoints = 0;
            m_NumIndices = 0;
            return;
        }
        if (pf.bJustDoMinimumTessFactor) {
            DefinePoint(0, 0, 0);
            DefinePoint(FXP_ONE, 0, 1);
            DefinePoint(FXP_ONE, FXP_ONE, 2);
            DefinePoint(0, FXP_ONE, 3);
            m_NumPoints = 4;
            if (m_outputPrimitive == OUTPUT_POINT) {
                DumpAllPoints();
            } else {
                // function orients them CCW if needed
                DefineClockwiseTriangle(0, 1, 3, 0);
                DefineClockwiseTriangle(1, 2, 3, 3);
                m_NumIndices = 6;
            }
            return;
        }
        QuadGeneratePoints(pf);
        if (m_outputPrimitive == OUTPUT_POINT) {
            DumpAllPoints();
            return;
        }
        QuadGenerateConnectivity(pf);
    }

    // ---- tri domain
    void TriProcessTessFactors(float tessFactor_Ueq0, float tessFactor_Veq0, float tessFactor_Weq0,
                               float insideTessFactor, thread ProcessedTri& pf) {
        // Is the patch culled? (NaN will pass)
        if (!(tessFactor_Ueq0 > 0) || !(tessFactor_Veq0 > 0) || !(tessFactor_Weq0 > 0)) {
            pf.bPatchCulled = true;
            return;
        }
        pf.bPatchCulled = false;
        float lowerBound, upperBound;
        Bounds(lowerBound, upperBound);
        tessFactor_Ueq0 = d3dMin(upperBound, d3dMax(lowerBound, tessFactor_Ueq0));
        tessFactor_Veq0 = d3dMin(upperBound, d3dMax(lowerBound, tessFactor_Veq0));
        tessFactor_Weq0 = d3dMin(upperBound, d3dMax(lowerBound, tessFactor_Weq0));
        if (HWIntegerPartitioning()) {
            tessFactor_Ueq0 = ceil(tessFactor_Ueq0);
            tessFactor_Veq0 = ceil(tessFactor_Veq0);
            tessFactor_Weq0 = ceil(tessFactor_Weq0);
        }
        // Clamp inside TessFactors
        if (m_originalPartitioning == PARTITIONING_FRACTIONAL_ODD) {
            if ((tessFactor_Ueq0 > MIN_ODD_TESSFACTOR_PLUS_HALF_EPSILON) ||
                (tessFactor_Veq0 > MIN_ODD_TESSFACTOR_PLUS_HALF_EPSILON) ||
                (tessFactor_Weq0 > MIN_ODD_TESSFACTOR_PLUS_HALF_EPSILON))
                lowerBound = MIN_ODD_TESSELLATION_FACTOR + EPSILON; // Force picture frame
        }
        insideTessFactor = d3dMin(upperBound, d3dMax(lowerBound, insideTessFactor));
        // Note the above clamps map NaN to lowerBound
        if (HWIntegerPartitioning()) insideTessFactor = ceil(insideTessFactor);
        m_NumPoints = 0;
        m_NumIndices = 0;
        const float outsideTessFactor[TRI_EDGES] = {tessFactor_Ueq0, tessFactor_Veq0, tessFactor_Weq0};
        if (HWIntegerPartitioning()) {
            for (int edge = 0; edge < TRI_EDGES; edge++)
                pf.outsideTessFactorParity[edge] = isEven(outsideTessFactor[edge]) ? PARITY_EVEN : PARITY_ODD;
            pf.insideTessFactorParity =
                (isEven(insideTessFactor) || (1.0f == insideTessFactor)) ? PARITY_EVEN : PARITY_ODD;
        } else {
            for (int edge = 0; edge < TRI_EDGES; edge++) pf.outsideTessFactorParity[edge] = m_originalParity;
            pf.insideTessFactorParity = m_originalParity;
        }
        for (int edge = 0; edge < TRI_EDGES; edge++) pf.outsideTessFactor[edge] = floatToFixed(outsideTessFactor[edge]);
        pf.insideTessFactor = floatToFixed(insideTessFactor);
        if (HWIntegerPartitioning() || Odd()) {
            // Special case if all TessFactors are 1
            if ((FXP_ONE == pf.insideTessFactor) && (FXP_ONE == pf.outsideTessFactor[Ueq0]) &&
                (FXP_ONE == pf.outsideTessFactor[Veq0]) && (FXP_ONE == pf.outsideTessFactor[Weq0])) {
                pf.bJustDoMinimumTessFactor = true;
                return;
            }
        }
        pf.bJustDoMinimumTessFactor = false;
        for (int edge = 0; edge < TRI_EDGES; edge++) {
            SetTessellationParity(pf.outsideTessFactorParity[edge]);
            ComputeTessFactorContext(pf.outsideTessFactor[edge], pf.outsideTessFactorCtx[edge]);
        }
        SetTessellationParity(pf.insideTessFactorParity);
        ComputeTessFactorContext(pf.insideTessFactor, pf.insideTessFactorCtx);
        // outside edge offsets and storage
        for (int edge = 0; edge < TRI_EDGES; edge++) {
            SetTessellationParity(pf.outsideTessFactorParity[edge]);
            pf.numPointsForOutsideEdge[edge] = NumPointsForTessFactor(pf.outsideTessFactor[edge]);
            m_NumPoints += pf.numPointsForOutsideEdge[edge];
        }
        m_NumPoints -= 3;
        // inside edge offsets
        SetTessellationParity(pf.insideTessFactorParity);
        pf.numPointsForInsideTessFactor = NumPointsForTessFactor(pf.insideTessFactor);
        {
            const int pointCountMin = Odd() ? 4 : 3;
            // max() allows degenerate transition regions when inside TessFactor == 1
            pf.numPointsForInsideTessFactor = max(pointCountMin, pf.numPointsForInsideTessFactor);
        }
        pf.insideEdgePointBaseOffset = m_NumPoints;
        // inside storage, including interior edges above
        {
            const int numInteriorRings = (pf.numPointsForInsideTessFactor >> 1) - 1;
            int numInteriorPoints;
            if (Odd())
                numInteriorPoints = TRI_EDGES * (numInteriorRings * (numInteriorRings + 1) - numInteriorRings);
            else
                numInteriorPoints = TRI_EDGES * (numInteriorRings * (numInteriorRings + 1)) + 1;
            m_NumPoints += numInteriorPoints;
        }
    }

    void TriGeneratePoints(thread const ProcessedTri& pf) {
        // Generate exterior ring edge points, clockwise starting from point V (VW, the U==0 edge)
        int pointOffset = 0;
        for (int edge = 0; edge < TRI_EDGES; edge++) {
            const int parity = edge & 0x1;
            const int startPoint = 0;
            const int endPoint = pf.numPointsForOutsideEdge[edge] - 1;
            for (int p = startPoint; p < endPoint; p++, pointOffset++) { // next edge starts with the end
                // whether to reverse point order given we are defining V or U (W implicit)
                const int q = (parity) ? p : endPoint - p;
                SetTessellationParity(pf.outsideTessFactorParity[edge]);
                const FXP fxpParam = PlacePointIn1D(pf.outsideTessFactorCtx[edge], q);
                if (edge == 0)
                    DefinePoint(0, fxpParam, pointOffset);
                else
                    DefinePoint(fxpParam, (edge == 2) ? FXP_ONE - fxpParam : 0, pointOffset);
            }
        }
        // Generate interior ring points, clockwise spiralling in
        SetTessellationParity(pf.insideTessFactorParity);
        const int startRing = 1;
        const int numRings = (pf.numPointsForInsideTessFactor >> 1);
        for (int ring = startRing; ring < numRings; ring++) {
            const int startPoint = ring;
            const int endPoint = pf.numPointsForInsideTessFactor - 1 - startPoint;
            for (int edge = 0; edge < TRI_EDGES; edge++) {
                const int parity = edge & 0x1;
                const int perpendicularAxisPoint = startPoint;
                FXP fxpPerpParam = PlacePointIn1D(pf.insideTessFactorCtx, perpendicularAxisPoint);
                // Map location to the right size in barycentric space (no over/underflow).
                fxpPerpParam *= FXP_TWO_THIRDS;
                fxpPerpParam = (fxpPerpParam + FXP_ONE_HALF /*round*/) >> FXP_FRACTION_BITS; // get back to n.16
                for (int p = startPoint; p < endPoint; p++, pointOffset++) { // next edge starts with the end
                    const int q = (parity) ? p : endPoint - (p - startPoint);
                    const FXP fxpParam = PlacePointIn1D(pf.insideTessFactorCtx, q);
                    // edge0 VW has perpendicular parameter U constant, edge1 WU V, edge2 UV W
                    const uint deriv = 2; // reciprocal is the rate of change of edge-parallel parameters
                    switch (edge) {
                    case 0:
                        DefinePoint(fxpPerpParam, fxpParam - (fxpPerpParam + 1 /*round*/) / deriv, pointOffset);
                        break;
                    case 1:
                        DefinePoint(fxpParam - (fxpPerpParam + 1 /*round*/) / deriv, fxpPerpParam, pointOffset);
                        break;
                    case 2:
                        DefinePoint(fxpParam - (fxpPerpParam + 1 /*round*/) / deriv,
                                    FXP_ONE - (fxpParam - (fxpPerpParam + 1 /*round*/) / deriv) - fxpPerpParam,
                                    pointOffset);
                        break;
                    }
                }
            }
        }
        if (!Odd()) DefinePoint(FXP_ONE_THIRD, FXP_ONE_THIRD, pointOffset); // Last point is the point at the center.
    }

    void TriGenerateConnectivity(thread const ProcessedTri& pf) {
        // Generate primitives for all the concentric rings, one side at a time for each ring
        const int startRing = 1;
        // +1 is so even tess includes the center point, which we want to now
        const int numRings = ((pf.numPointsForInsideTessFactor + 1) >> 1);
        thread const TessFactorContext* outsideTessFactorCtx[TRI_EDGES] = {
            &pf.outsideTessFactorCtx[Ueq0], &pf.outsideTessFactorCtx[Veq0], &pf.outsideTessFactorCtx[Weq0]};
        int outsideTessFactorParity[TRI_EDGES] = {pf.outsideTessFactorParity[Ueq0], pf.outsideTessFactorParity[Veq0],
                                                  pf.outsideTessFactorParity[Weq0]};
        int numPointsForOutsideEdge[TRI_EDGES] = {pf.numPointsForOutsideEdge[Ueq0], pf.numPointsForOutsideEdge[Veq0],
                                                  pf.numPointsForOutsideEdge[Weq0]};
        int insideEdgePointBaseOffset = pf.insideEdgePointBaseOffset;
        int outsideEdgePointBaseOffset = 0;
        for (int ring = startRing; ring < numRings; ring++) {
            const int numPointsForInsideEdge = pf.numPointsForInsideTessFactor - 2 * ring;
            const int edge0InsidePointBaseOffset = insideEdgePointBaseOffset;
            const int edge0OutsidePointBaseOffset = outsideEdgePointBaseOffset;
            for (int edge = 0; edge < TRI_EDGES; edge++) {
                const int numTriangles = numPointsForInsideEdge + numPointsForOutsideEdge[edge] - 2;
                int insideBaseOffset;
                int outsideBaseOffset;
                if (edge == 2) {
                    m_IndexPatchContext.insidePointIndexDeltaToRealValue = insideEdgePointBaseOffset;
                    m_IndexPatchContext.insidePointIndexBadValue = numPointsForInsideEdge - 1;
                    m_IndexPatchContext.insidePointIndexReplacementValue = edge0InsidePointBaseOffset;
                    // past inside patched index range
                    m_IndexPatchContext.outsidePointIndexPatchBase = m_IndexPatchContext.insidePointIndexBadValue + 1;
                    m_IndexPatchContext.outsidePointIndexDeltaToRealValue =
                        outsideEdgePointBaseOffset - m_IndexPatchContext.outsidePointIndexPatchBase;
                    m_IndexPatchContext.outsidePointIndexBadValue =
                        m_IndexPatchContext.outsidePointIndexPatchBase + numPointsForOutsideEdge[edge] - 1;
                    m_IndexPatchContext.outsidePointIndexReplacementValue = edge0OutsidePointBaseOffset;
                    SetUsingPatchedIndices(true);
                    insideBaseOffset = 0;
                    outsideBaseOffset = m_IndexPatchContext.outsidePointIndexPatchBase;
                } else {
                    insideBaseOffset = insideEdgePointBaseOffset;
                    outsideBaseOffset = outsideEdgePointBaseOffset;
                }
                if (!WantUnit(numTriangles, ring != startRing)) {
                } else if (ring == startRing) {
                    StitchTransition(m_NumIndices, insideBaseOffset, pf.insideTessFactorCtx.numHalfTessFactorPoints,
                                     pf.insideTessFactorParity, outsideBaseOffset,
                                     outsideTessFactorCtx[edge]->numHalfTessFactorPoints, outsideTessFactorParity[edge]);
                } else {
                    StitchRegular(/*bTrapezoid*/ true, DIAGONALS_MIRRORED, m_NumIndices, numPointsForInsideEdge,
                                  insideBaseOffset, outsideBaseOffset);
                }
                if (2 == edge) SetUsingPatchedIndices(false);
                m_NumIndices += numTriangles * 3;
                outsideEdgePointBaseOffset += numPointsForOutsideEdge[edge] - 1;
                insideEdgePointBaseOffset += numPointsForInsideEdge - 1;
                numPointsForOutsideEdge[edge] = numPointsForInsideEdge;
            }
            if (startRing == ring) {
                for (int edge = 0; edge < TRI_EDGES; edge++) {
                    outsideTessFactorCtx[edge] = &pf.insideTessFactorCtx;
                    outsideTessFactorParity[edge] = pf.insideTessFactorParity;
                }
            }
        }
        if (Odd()) {
            // Triangulate center (a single triangle)
            if (WantUnit(1))
                DefineClockwiseTriangle(outsideEdgePointBaseOffset, outsideEdgePointBaseOffset + 1,
                                        outsideEdgePointBaseOffset + 2, m_NumIndices);
            m_NumIndices += 3;
        }
    }

    void TessellateTriDomain(float tessFactor_Ueq0, float tessFactor_Veq0, float tessFactor_Weq0, float insideTessFactor) {
        ProcessedTri pf;
        TriProcessTessFactors(tessFactor_Ueq0, tessFactor_Veq0, tessFactor_Weq0, insideTessFactor, pf);
        if (pf.bPatchCulled) {
            m_NumPoints = 0;
            m_NumIndices = 0;
            return;
        }
        if (pf.bJustDoMinimumTessFactor) {
            DefinePoint(0, FXP_ONE, 0); // V=1 (beginning of Ueq0 edge VW)
            DefinePoint(0, 0, 1);       // W=1 (beginning of Veq0 edge WU)
            DefinePoint(FXP_ONE, 0, 2); // U=1 (beginning of Weq0 edge UV)
            m_NumPoints = 3;
            if (m_outputPrimitive == OUTPUT_POINT) {
                DumpAllPoints();
            } else {
                // function orients them CCW if needed
                DefineClockwiseTriangle(0, 1, 2, m_NumIndices);
                m_NumIndices = 3;
            }
            return;
        }
        TriGeneratePoints(pf);
        if (m_outputPrimitive == OUTPUT_POINT) {
            DumpAllPoints();
            return;
        }
        TriGenerateConnectivity(pf);
    }

    // ---- point lookup (mesh tessellator): point idx of the patch as TriGeneratePoints /
    // QuadGeneratePoints define it, (u, v) without the loops over the points before it
    float2 Uv(FXP u, FXP v) const { return float2(fixedToFloat(u), fixedToFloat(v)); }

    float2 TriPointAt(thread const ProcessedTri& pf, int idx) {
        if (pf.bJustDoMinimumTessFactor) {
            return idx == 0 ? float2(0.0f, 1.0f) : idx == 1 ? float2(0.0f) : float2(1.0f, 0.0f);
        }
        int base = 0;
        for (int edge = 0; edge < TRI_EDGES; edge++) {
            const int endPoint = pf.numPointsForOutsideEdge[edge] - 1;
            if (idx < base + endPoint) {
                const int p = idx - base;
                const int q = (edge & 0x1) ? p : endPoint - p;
                SetTessellationParity(pf.outsideTessFactorParity[edge]);
                const FXP fxpParam = PlacePointIn1D(pf.outsideTessFactorCtx[edge], q);
                if (edge == 0) return Uv(0, fxpParam);
                return Uv(fxpParam, (edge == 2) ? FXP_ONE - fxpParam : 0);
            }
            base += endPoint;
        }
        SetTessellationParity(pf.insideTessFactorParity);
        const int numRings = (pf.numPointsForInsideTessFactor >> 1);
        for (int ring = 1; ring < numRings; ring++) {
            const int startPoint = ring;
            const int endPoint = pf.numPointsForInsideTessFactor - 1 - startPoint;
            const int perEdge = endPoint - startPoint;
            if (idx < base + TRI_EDGES * perEdge) {
                const int edge = (idx - base) / perEdge;
                const int p = startPoint + (idx - base) % perEdge;
                FXP fxpPerpParam = PlacePointIn1D(pf.insideTessFactorCtx, startPoint);
                fxpPerpParam *= FXP_TWO_THIRDS;
                fxpPerpParam = (fxpPerpParam + FXP_ONE_HALF /*round*/) >> FXP_FRACTION_BITS;
                const int q = (edge & 0x1) ? p : endPoint - (p - startPoint);
                const FXP fxpParam = PlacePointIn1D(pf.insideTessFactorCtx, q);
                const uint deriv = 2;
                if (edge == 0) return Uv(fxpPerpParam, fxpParam - (fxpPerpParam + 1 /*round*/) / deriv);
                if (edge == 1) return Uv(fxpParam - (fxpPerpParam + 1 /*round*/) / deriv, fxpPerpParam);
                return Uv(fxpParam - (fxpPerpParam + 1 /*round*/) / deriv,
                          FXP_ONE - (fxpParam - (fxpPerpParam + 1 /*round*/) / deriv) - fxpPerpParam);
            }
            base += TRI_EDGES * perEdge;
        }
        return Uv(FXP_ONE_THIRD, FXP_ONE_THIRD); // the center (even)
    }

    float2 QuadPointAt(thread const ProcessedQuad& pf, int idx) {
        if (pf.bJustDoMinimumTessFactor) {
            return idx == 0 ? float2(0.0f) : idx == 1 ? float2(1.0f, 0.0f) : idx == 2 ? float2(1.0f) : float2(0.0f, 1.0f);
        }
        int base = 0;
        for (int edge = 0; edge < QUAD_EDGES; edge++) {
            const int endPoint = pf.numPointsForOutsideEdge[edge] - 1;
            if (idx < base + endPoint) {
                const int p = idx - base;
                const int q = ((edge == 1) || (edge == 2)) ? p : endPoint - p;
                SetTessellationParity(pf.outsideTessFactorParity[edge]);
                const FXP fxpParam = PlacePointIn1D(pf.outsideTessFactorCtx[edge], q);
                if (edge & 0x1) return Uv(fxpParam, (edge == 3) ? FXP_ONE : 0);
                return Uv((edge == 2) ? FXP_ONE : 0, fxpParam);
            }
            base += endPoint;
        }
        const int minNumPointsForTessFactor = min(pf.numPointsForInsideTessFactor[U], pf.numPointsForInsideTessFactor[V]);
        const int numRings = (minNumPointsForTessFactor >> 1);
        for (int ring = 1; ring < numRings; ring++) {
            const int startPoint = ring;
            const int endPoint[QUAD_AXES] = {pf.numPointsForInsideTessFactor[U] - 1 - startPoint,
                                             pf.numPointsForInsideTessFactor[V] - 1 - startPoint};
            for (int edge = 0; edge < QUAD_EDGES; edge++) {
                const int parity[QUAD_AXES] = {edge & 0x1, ((edge + 1) & 0x1)};
                const int n = endPoint[parity[1]] - startPoint;
                if (idx < base + n) {
                    const int p = startPoint + (idx - base);
                    const int perpendicularAxisPoint = (edge < 2) ? startPoint : endPoint[parity[0]];
                    SetTessellationParity(pf.insideTessFactorParity[parity[0]]);
                    const FXP fxpPerpParam = PlacePointIn1D(pf.insideTessFactorCtx[parity[0]], perpendicularAxisPoint);
                    SetTessellationParity(pf.insideTessFactorParity[parity[1]]);
                    const int q = ((edge == 1) || (edge == 2)) ? p : endPoint[parity[1]] - (p - startPoint);
                    const FXP fxpParam = PlacePointIn1D(pf.insideTessFactorCtx[parity[1]], q);
                    if (parity[1]) return Uv(fxpPerpParam, fxpParam);
                    return Uv(fxpParam, fxpPerpParam);
                }
                base += n;
            }
        }
        // the degenerate row of points of even tessellation
        const int k = idx - base;
        if ((pf.numPointsForInsideTessFactor[U] > pf.numPointsForInsideTessFactor[V]) &&
            (PARITY_EVEN == pf.insideTessFactorParity[V])) {
            SetTessellationParity(pf.insideTessFactorParity[U]);
            return Uv(PlacePointIn1D(pf.insideTessFactorCtx[U], numRings + k), FXP_ONE_HALF /*middle*/);
        }
        const int endPoint = pf.numPointsForInsideTessFactor[V] - 1 - numRings;
        SetTessellationParity(pf.insideTessFactorParity[V]);
        return Uv(FXP_ONE_HALF /*middle*/, PlacePointIn1D(pf.insideTessFactorCtx[V], endPoint - k));
    }
};
)MSL";

// The compute tessellator's kernels (after the core, `using namespace ps4tess`)
static const char* const kKernels = R"MSL(
struct Params {
    uint domain;
    uint partitioning;
    uint output;
    uint patch_count;
    uint point_capacity;
    uint index_capacity;
    uint base_instance;
    uint pad;
};

struct Result {
    uint draw[5];
    uint dropped;
    uint needed_points;
    uint needed_indices;
};

// One patch, counted (points / indices null) or emitted.
static void Tessellate(constant Params& p, const device half* factors, uint patch, device float4* points,
                       device uint* indices, uint point_base, uint index_base, thread int& num_points,
                       thread int& num_indices) {
    Tessellator t;
    t.Init(int(p.partitioning), int(p.output), int(p.domain));
    t.m_points = points;
    t.m_indices = indices;
    t.m_pointBase = point_base;
    t.m_indexBase = index_base;
    t.m_patch = patch;
    if (p.domain == DOMAIN_TRI) {
        const device half* f = factors + patch * 4; // MTLTriangleTessellationFactorsHalf
        t.TessellateTriDomain(float(f[0]), float(f[1]), float(f[2]), float(f[3]));
    } else {
        const device half* f = factors + patch * 6; // MTLQuadTessellationFactorsHalf
        t.TessellateQuadDomain(float(f[0]), float(f[1]), float(f[2]), float(f[3]), float(f[4]), float(f[5]));
    }
    num_points = t.m_NumPoints;
    num_indices = t.m_NumIndices;
}

kernel void ps4_tess_count(constant Params& p [[buffer(0)]], const device half* factors [[buffer(1)]],
                           device uint2* counts [[buffer(2)]], uint id [[thread_position_in_grid]]) {
    if (id >= p.patch_count) return;
    int num_points, num_indices;
    Tessellate(p, factors, id, nullptr, nullptr, 0, 0, num_points, num_indices);
    counts[id] = uint2(uint(num_points), uint(num_indices));
}

// One threadgroup (kOffsetsThreads threads at most): each thread sums a contiguous run of patches,
// the threadgroup scans the run sums (Hillis-Steele), and each thread writes its patches' bases. A
// patch is dropped when the points or indices of it and all patches before it exceed the capacity
// (the suffix past the capacity; the caller grows the capacities from the feedback).
kernel void ps4_tess_offsets(constant Params& p [[buffer(0)]], const device uint2* counts [[buffer(2)]],
                             device uint2* offsets [[buffer(3)]], device Result* result [[buffer(4)]],
                             device atomic_uint* feedback [[buffer(7)]], uint tid [[thread_position_in_threadgroup]],
                             uint tg [[threads_per_threadgroup]]) {
    threadgroup uint2 sums[1024];
    threadgroup atomic_uint dropped, first_dropped_index; // indices before the first dropped patch
    const uint n = p.patch_count;
    const uint run = (n + tg - 1) / tg;
    const uint first = min(n, tid * run), last = min(n, first + run);
    uint2 mine = uint2(0);
    for (uint i = first; i < last; ++i) mine += counts[i];
    sums[tid] = mine;
    if (tid == 0) {
        atomic_store_explicit(&dropped, 0u, memory_order_relaxed);
        atomic_store_explicit(&first_dropped_index, 0xffffffffu, memory_order_relaxed);
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    for (uint d = 1; d < tg; d <<= 1) {
        const uint2 add = tid >= d ? sums[tid - d] : uint2(0);
        threadgroup_barrier(mem_flags::mem_threadgroup);
        sums[tid] += add;
        threadgroup_barrier(mem_flags::mem_threadgroup);
    }
    uint2 base = sums[tid] - mine; // exclusive
    uint mine_dropped = 0;
    for (uint i = first; i < last; ++i) {
        const uint2 c = counts[i];
        if (base.x + c.x > p.point_capacity || base.y + c.y > p.index_capacity) {
            offsets[i] = uint2(0xffffffffu);
            if (!mine_dropped) atomic_fetch_min_explicit(&first_dropped_index, base.y, memory_order_relaxed);
            mine_dropped += 1;
        } else {
            offsets[i] = base;
        }
        base += c;
    }
    if (mine_dropped) atomic_fetch_add_explicit(&dropped, mine_dropped, memory_order_relaxed);
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (tid != 0) return;
    const uint2 total = sums[tg - 1];
    const uint ndrop = atomic_load_explicit(&dropped, memory_order_relaxed);
    // the kept patches are a prefix (the bases only grow): their indices are those before the first
    // dropped patch, the smallest base of a dropped one
    const uint kept_indices = ndrop ? atomic_load_explicit(&first_dropped_index, memory_order_relaxed) : total.y;
    result->draw[0] = kept_indices; // indexCount
    result->draw[1] = 1;            // instanceCount
    result->draw[2] = 0;            // indexStart
    result->draw[3] = 0;            // baseVertex
    result->draw[4] = p.base_instance;
    result->dropped = ndrop;
    result->needed_points = total.x;
    result->needed_indices = total.y;
    atomic_fetch_max_explicit(&feedback[0], total.x, memory_order_relaxed);
    atomic_fetch_max_explicit(&feedback[1], total.y, memory_order_relaxed);
}

kernel void ps4_tess_emit(constant Params& p [[buffer(0)]], const device half* factors [[buffer(1)]],
                          const device uint2* offsets [[buffer(3)]], device float4* points [[buffer(5)]],
                          device uint* indices [[buffer(6)]], uint id [[thread_position_in_grid]]) {
    if (id >= p.patch_count) return;
    const uint2 base = offsets[id];
    if (base.x == 0xffffffffu) return; // dropped: over the capacity
    int num_points, num_indices;
    Tessellate(p, factors, id, points, indices, base.x, base.y, num_points, num_indices);
}

// ---- PS4_GNM_TESS_MULTI (ps4_gnm_tess_multi.h): the three kernels over many draws' jobs, each thread doing what
// the per-draw kernel's thread did for its job, into the job's buffers.
struct TessJob {
    Params p;
    const device half* factors;
    device uint2* counts;
    device uint2* offsets;
    device Result* result;
    device float4* points;
    device uint* indices;
    device atomic_uint* feedback;
    uint patch_first;
    uint pad;
};
struct TessHeader {
    uint n;
    uint total;
    uint pad[2];
};

// Tessellate with the job's Params (copied to the thread)
static void TessellateJob(thread const Params& p, const device half* factors, uint patch, device float4* points,
                          device uint* indices, uint point_base, uint index_base, thread int& num_points,
                          thread int& num_indices) {
    Tessellator t;
    t.Init(int(p.partitioning), int(p.output), int(p.domain));
    t.m_points = points;
    t.m_indices = indices;
    t.m_pointBase = point_base;
    t.m_indexBase = index_base;
    t.m_patch = patch;
    if (p.domain == DOMAIN_TRI) {
        const device half* f = factors + patch * 4;
        t.TessellateTriDomain(float(f[0]), float(f[1]), float(f[2]), float(f[3]));
    } else {
        const device half* f = factors + patch * 6;
        t.TessellateQuadDomain(float(f[0]), float(f[1]), float(f[2]), float(f[3]), float(f[4]), float(f[5]));
    }
    num_points = t.m_NumPoints;
    num_indices = t.m_NumIndices;
}

// the last job whose first thread is at or before id (ps4gnm_tess::MultiJobOf)
static uint JobOf(const device TessJob* jobs, uint n, uint id) {
    uint lo = 0, hi = n;
    while (hi - lo > 1) {
        const uint mid = (lo + hi) / 2;
        if (jobs[mid].patch_first <= id) lo = mid;
        else hi = mid;
    }
    return lo;
}

kernel void ps4_tess_count_multi(const device TessJob* jobs [[buffer(0)]], constant TessHeader& h [[buffer(1)]],
                                 uint id [[thread_position_in_grid]]) {
    if (id >= h.total) return;
    const device TessJob& j = jobs[JobOf(jobs, h.n, id)];
    const Params p = j.p;
    const uint patch = id - j.patch_first;
    if (patch >= p.patch_count) return;
    int num_points, num_indices;
    TessellateJob(p, j.factors, patch, nullptr, nullptr, 0, 0, num_points, num_indices);
    j.counts[patch] = uint2(uint(num_points), uint(num_indices));
}

// one threadgroup per job: ps4_tess_offsets of that job (its result does not depend on the threadgroup's width)
kernel void ps4_tess_offsets_multi(const device TessJob* jobs [[buffer(0)]], constant TessHeader& h [[buffer(1)]],
                                   uint tid [[thread_position_in_threadgroup]], uint tg [[threads_per_threadgroup]],
                                   uint job [[threadgroup_position_in_grid]]) {
    threadgroup uint2 sums[1024];
    threadgroup atomic_uint dropped, first_dropped_index;
    if (job >= h.n) return; // (uniform per threadgroup)
    const device TessJob& j = jobs[job];
    const Params p = j.p;
    const device uint2* counts = j.counts;
    device uint2* offsets = j.offsets;
    const uint n = p.patch_count;
    const uint run = (n + tg - 1) / tg;
    const uint first = min(n, tid * run), last = min(n, first + run);
    uint2 mine = uint2(0);
    for (uint i = first; i < last; ++i) mine += counts[i];
    sums[tid] = mine;
    if (tid == 0) {
        atomic_store_explicit(&dropped, 0u, memory_order_relaxed);
        atomic_store_explicit(&first_dropped_index, 0xffffffffu, memory_order_relaxed);
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    for (uint d = 1; d < tg; d <<= 1) {
        const uint2 add = tid >= d ? sums[tid - d] : uint2(0);
        threadgroup_barrier(mem_flags::mem_threadgroup);
        sums[tid] += add;
        threadgroup_barrier(mem_flags::mem_threadgroup);
    }
    uint2 base = sums[tid] - mine;
    uint mine_dropped = 0;
    for (uint i = first; i < last; ++i) {
        const uint2 c = counts[i];
        if (base.x + c.x > p.point_capacity || base.y + c.y > p.index_capacity) {
            offsets[i] = uint2(0xffffffffu);
            if (!mine_dropped) atomic_fetch_min_explicit(&first_dropped_index, base.y, memory_order_relaxed);
            mine_dropped += 1;
        } else {
            offsets[i] = base;
        }
        base += c;
    }
    if (mine_dropped) atomic_fetch_add_explicit(&dropped, mine_dropped, memory_order_relaxed);
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (tid != 0) return;
    const uint2 total = sums[tg - 1];
    const uint ndrop = atomic_load_explicit(&dropped, memory_order_relaxed);
    const uint kept_indices = ndrop ? atomic_load_explicit(&first_dropped_index, memory_order_relaxed) : total.y;
    device Result* result = j.result;
    result->draw[0] = kept_indices;
    result->draw[1] = 1;
    result->draw[2] = 0;
    result->draw[3] = 0;
    result->draw[4] = p.base_instance;
    result->dropped = ndrop;
    result->needed_points = total.x;
    result->needed_indices = total.y;
    atomic_fetch_max_explicit(&j.feedback[0], total.x, memory_order_relaxed);
    atomic_fetch_max_explicit(&j.feedback[1], total.y, memory_order_relaxed);
}

kernel void ps4_tess_emit_multi(const device TessJob* jobs [[buffer(0)]], constant TessHeader& h [[buffer(1)]],
                                uint id [[thread_position_in_grid]]) {
    if (id >= h.total) return;
    const device TessJob& j = jobs[JobOf(jobs, h.n, id)];
    const Params p = j.p;
    const uint patch = id - j.patch_first;
    if (patch >= p.patch_count) return;
    const uint2 base = j.offsets[patch];
    if (base.x == 0xffffffffu) return;
    int num_points, num_indices;
    TessellateJob(p, j.factors, patch, j.points, j.indices, base.x, base.y, num_points, num_indices);
}
)MSL";

// ---- mesh tessellator (ps4_gnm_tessellator.h): what the object and the mesh stage share
static const char* const kMeshShared = R"MSL(
constant constexpr uint kMeshThreads = 128;
constant constexpr uint kMaxMeshGroups = 1024;
constant constexpr uint kHashSlots = 512;

struct MeshParams {
    uint domain;
    uint partitioning;
    uint output;
    uint patch_count;
    uint patches_per_object;
    uint max_v;
    uint max_p;
    uint base_instance;
    uint scratch_capacity; // point indices (ushort) the pre-stitch scratch holds
    uint prestitch_max;    // patches of at most this many triangles are pre-stitched
    uint pad0, pad1;
};

// The pre-stitch scratch (buffer(23)): a bump counter (ushorts used), then the point indices.
constant constexpr uint kScratchHeaderUints = 4;
constant constexpr uint kNotStitched = 0xffffffffu;

// The object stage's mesh threadgroups. entries[g]: triangle count - 1 (bits 0-8), first triangle
// (9-22), the whole patch in one threadgroup with its own point numbering (23), patch - first_patch (24-31).
// scratch[i]: where patch first_patch + i's point indices start in the scratch (in ushorts after the
// header; kNotStitched: the mesh stage stitches its triangles itself).
struct Payload {
    uint first_patch;
    uint entries[kMaxMeshGroups];
    uint scratch[32];
};

// The mesh threadgroups of one patch: their first triangles to starts[0, cap) (null: counted only);
// with idx, all its triangles stitched there too (point indices of the patch, storage order).
static void PackPatch(constant MeshParams& p, const device half* factors, uint patch, threadgroup ushort* starts,
                      int cap, device ushort* idx, thread int& groups, thread int& triangles, thread int& points) {
    Tessellator t;
    t.Init(int(p.partitioning), int(p.output), int(p.domain));
    t.m_tgIndices = starts;
    t.m_devIdx = idx;
    t.m_idxHi = cap;
    t.m_unitMod = -1;
    t.m_packMaxV = int(p.max_v);
    t.m_packMaxP = int(p.max_p);
    groups = 0;
    triangles = 0;
    points = 0;
    if (p.domain == DOMAIN_TRI) {
        ProcessedTri pf;
        const device half* f = factors + patch * 4; // MTLTriangleTessellationFactorsHalf
        t.TriProcessTessFactors(float(f[0]), float(f[1]), float(f[2]), float(f[3]), pf);
        if (pf.bPatchCulled) return;
        if (pf.bJustDoMinimumTessFactor) {
            t.m_NumPoints = 3;
            t.Pack(1);
            if (idx) t.DefineClockwiseTriangle(0, 1, 2, 0);
            t.m_NumIndices = 3;
        } else {
            t.TriGenerateConnectivity(pf);
        }
    } else {
        ProcessedQuad pf;
        const device half* f = factors + patch * 6; // MTLQuadTessellationFactorsHalf
        t.QuadProcessTessFactors(float(f[0]), float(f[1]), float(f[2]), float(f[3]), float(f[4]), float(f[5]), pf);
        if (pf.bPatchCulled) return;
        if (pf.bJustDoMinimumTessFactor) {
            t.m_NumPoints = 4;
            t.Pack(2);
            if (idx) {
                t.DefineClockwiseTriangle(0, 1, 3, 0);
                t.DefineClockwiseTriangle(1, 2, 3, 3);
            }
            t.m_NumIndices = 6;
        } else {
            t.QuadGenerateConnectivity(pf);
        }
    }
    groups = t.m_packGroups;
    triangles = t.m_NumIndices / 3;
    points = t.m_NumPoints;
}
)MSL";

// The object function (in the kernels' library): one thread per patch, patches_per_object patches
// per threadgroup (one SIMD group). Patches whose groups do not fit kMaxMeshGroups are dropped and
// counted; the caller lowers patches_per_object from the feedback.
static const char* const kObject = R"MSL(
[[object]] void ps4_tess_object(object_data Payload& payload [[payload]], mesh_grid_properties grid,
                                constant MeshParams& p [[buffer(20)]], device atomic_uint* feedback [[buffer(21)]],
                                const device half* factors [[buffer(22)]], device atomic_uint* scratch [[buffer(23)]],
                                uint tid [[thread_index_in_threadgroup]], uint tg [[threadgroup_position_in_grid]]) {
    threadgroup ushort starts[kMaxMeshGroups];
    const uint first = tg * p.patches_per_object;
    const uint patch = first + tid;
    const bool mine = tid < p.patches_per_object && patch < p.patch_count;
    int groups = 0, triangles = 0, points = 0;
    if (mine) PackPatch(p, factors, patch, nullptr, 0, nullptr, groups, triangles, points);
    const uint off = simd_prefix_exclusive_sum(uint(groups));
    const uint kept = off + uint(groups) <= kMaxMeshGroups ? uint(groups) : 0u;
    const uint kept_off = simd_prefix_exclusive_sum(kept);
    const uint total = simd_sum(kept);
    // pre-stitch: the small patches' triangles stitched here once (one thread per patch) into the
    // scratch, so their mesh threadgroups only read them; space for the whole threadgroup's at once
    const uint pre = (kept && uint(triangles) <= p.prestitch_max) ? 3u * uint(triangles) : 0u;
    const uint pre_off = simd_prefix_exclusive_sum(pre);
    const uint pre_total = simd_sum(pre);
    uint base = 0;
    if (tid == 0 && pre_total) {
        base = atomic_fetch_add_explicit(&scratch[0], pre_total, memory_order_relaxed);
        atomic_fetch_max_explicit(&feedback[6], base + pre_total, memory_order_relaxed);
    }
    base = simd_broadcast(base, 0);
    const bool stitched = pre && base + pre_total <= p.scratch_capacity;
    if (mine) atomic_fetch_add_explicit(&feedback[4], 1u, memory_order_relaxed);
    if (groups > 0) {
        atomic_fetch_max_explicit(&feedback[0], uint(groups), memory_order_relaxed);
        if (!kept) atomic_fetch_add_explicit(&feedback[1], 1u, memory_order_relaxed);
        atomic_fetch_add_explicit(&feedback[3], uint(triangles), memory_order_relaxed);
        atomic_fetch_add_explicit(&feedback[5], uint(groups), memory_order_relaxed);
    }
    if (kept) {
        device ushort* idx = stitched ? (device ushort*)(scratch + kScratchHeaderUints) + base + pre_off : nullptr;
        PackPatch(p, factors, patch, starts + kept_off, int(kept), idx, groups, triangles, points);
        const uint whole = (kept == 1u && uint(points) <= p.max_v) ? (1u << 23) : 0u;
        for (uint i = 0; i < kept; ++i) {
            const uint t0 = starts[kept_off + i];
            const uint t1 = i + 1u < kept ? uint(starts[kept_off + i + 1u]) : uint(triangles);
            payload.entries[kept_off + i] = (t1 - t0 - 1u) | (t0 << 9) | whole | (tid << 24);
        }
    }
    payload.scratch[tid] = stitched ? base + pre_off : kNotStitched;
    if (tid == 0) {
        payload.first_patch = first;
        grid.set_threadgroups_per_grid(uint3(total, 1, 1));
    }
}
)MSL";

// The mesh stage's part (PS4TESS_DOMAIN, _PARTITIONING, _OUTPUT, _MAX_V, _MAX_P defined before).
// Each thread stitches every kMeshThreads-th unit of the patch, the units' triangles in the
// threadgroup's range go to idx (point indices of the patch); the points are numbered locally in
// first-use order of a hash of them (or by the patch's own numbering when one threadgroup holds
// the whole patch), then every local point is evaluated once (MeshPoint + the domain shader).
static const char* const kMeshStage = R"MSL(
#if PS4TESS_DOMAIN == 0
typedef ProcessedTri MeshProcessed;
#else
typedef ProcessedQuad MeshProcessed;
#endif

struct MeshShared {
    ushort idx[3 * PS4TESS_MAX_P];
    ushort corner_slot[3 * PS4TESS_MAX_P];
    atomic_uint keys[kHashSlots];
    ushort slot_local[kHashSlots];
    ushort global_of[PS4TESS_MAX_V];
    uint scan[kMeshThreads / 32];
};

struct MeshState {
    Tessellator t;
    MeshProcessed pf;
    uint patch;
    uint num_vertices;
    uint num_indices;
    bool whole;
};

static void MeshBegin(thread MeshState& s, threadgroup MeshShared& sh, const object_data Payload& pl,
                      const device half* factors, device atomic_uint* feedback, const device uint* scratch, uint group,
                      uint tid) {
    const uint e = pl.entries[group];
    const uint count = (e & 0x1ffu) + 1u, t0 = (e >> 9) & 0x3fffu;
    s.patch = pl.first_patch + (e >> 24);
    s.whole = ((e >> 23) & 1u) != 0u;
    s.t.Init(PS4TESS_PARTITIONING, PS4TESS_OUTPUT, PS4TESS_DOMAIN);
    s.t.m_patch = s.patch;
#if PS4TESS_DOMAIN == 0
    const device half* f = factors + s.patch * 4;
    s.t.TriProcessTessFactors(float(f[0]), float(f[1]), float(f[2]), float(f[3]), s.pf);
    const int num_points = s.pf.bJustDoMinimumTessFactor ? 3 : s.t.m_NumPoints;
#else
    const device half* f = factors + s.patch * 6;
    s.t.QuadProcessTessFactors(float(f[0]), float(f[1]), float(f[2]), float(f[3]), float(f[4]), float(f[5]), s.pf);
    const int num_points = s.pf.bJustDoMinimumTessFactor ? 4 : s.t.m_NumPoints;
#endif
    for (uint i = tid; i < kHashSlots; i += kMeshThreads)
        atomic_store_explicit(&sh.keys[i], 0xffffffffu, memory_order_relaxed);
    const uint stitched = pl.scratch[e >> 24];
    if (stitched != kNotStitched) { // the object stage stitched the patch: this threadgroup's triangles
        const device ushort* src = (const device ushort*)(scratch + kScratchHeaderUints) + stitched + 3u * t0;
        for (uint c = tid; c < 3u * count; c += kMeshThreads) sh.idx[c] = src[c];
    } else if (s.pf.bJustDoMinimumTessFactor) {
        s.t.m_tgIndices = sh.idx;
        s.t.m_idxLo = int(3u * t0);
        s.t.m_idxHi = int(3u * (t0 + count));
        if (tid == 0) {
#if PS4TESS_DOMAIN == 0
            s.t.DefineClockwiseTriangle(0, 1, 2, 0);
#else
            s.t.DefineClockwiseTriangle(0, 1, 3, 0);
            s.t.DefineClockwiseTriangle(1, 2, 3, 3);
#endif
        }
    } else {
        s.t.m_tgIndices = sh.idx;
        s.t.m_idxLo = int(3u * t0);
        s.t.m_idxHi = int(3u * (t0 + count));
        s.t.m_unitMod = int(kMeshThreads);
        s.t.m_unitRem = int(tid);
#if PS4TESS_DOMAIN == 0
        s.t.TriGenerateConnectivity(s.pf);
#else
        s.t.QuadGenerateConnectivity(s.pf);
#endif
    }
    s.num_indices = 3u * count;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (s.whole) {
        s.num_vertices = uint(num_points);
        return;
    }
    for (uint c = tid; c < s.num_indices; c += kMeshThreads) {
        const uint key = sh.idx[c];
        uint slot = (key * 2654435761u) >> 23; // kHashSlots = 512
        for (;;) {
            uint expected = 0xffffffffu;
            if (atomic_compare_exchange_weak_explicit(&sh.keys[slot], &expected, key, memory_order_relaxed,
                                                      memory_order_relaxed))
                break;
            if (expected == key) break;
            if (expected != 0xffffffffu) slot = (slot + 1u) & (kHashSlots - 1u);
        }
        sh.corner_slot[c] = ushort(slot);
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    constexpr uint per = kHashSlots / kMeshThreads;
    uint mine = 0;
    for (uint i = 0; i < per; ++i)
        mine += atomic_load_explicit(&sh.keys[tid * per + i], memory_order_relaxed) != 0xffffffffu ? 1u : 0u;
    const uint simd_off = simd_prefix_exclusive_sum(mine);
    const uint simd_total = simd_sum(mine);
    if ((tid & 31u) == 0u) sh.scan[tid >> 5] = simd_total;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    uint base = simd_off, total = 0;
    for (uint w = 0; w < kMeshThreads / 32; ++w) {
        if (w < (tid >> 5)) base += sh.scan[w];
        total += sh.scan[w];
    }
    for (uint i = 0; i < per; ++i) {
        const uint slot = tid * per + i;
        const uint key = atomic_load_explicit(&sh.keys[slot], memory_order_relaxed);
        if (key == 0xffffffffu) continue;
        sh.slot_local[slot] = ushort(base);
        if (base < PS4TESS_MAX_V) sh.global_of[base] = ushort(key);
        base++;
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (total > PS4TESS_MAX_V) { // the packing's bound did not hold: dropped, counted
        if (tid == 0) atomic_fetch_add_explicit(&feedback[2], 1u, memory_order_relaxed);
        s.num_vertices = 0;
        s.num_indices = 0;
        return;
    }
    for (uint c = tid; c < s.num_indices; c += kMeshThreads) sh.idx[c] = sh.slot_local[sh.corner_slot[c]];
    threadgroup_barrier(mem_flags::mem_threadgroup);
    s.num_vertices = total;
}

// Local point v as the compute tessellator's domain point: (u, v, w, patch), quads w = 0.
static float4 MeshPoint(thread MeshState& s, threadgroup const MeshShared& sh, uint v) {
    const int idx = s.whole ? int(v) : int(sh.global_of[v]);
#if PS4TESS_DOMAIN == 0
    const float2 uv = s.t.TriPointAt(s.pf, idx);
    return float4(uv.x, uv.y, 1.0f - uv.x - uv.y, as_type<float>(s.patch));
#else
    const float2 uv = s.t.QuadPointAt(s.pf, idx);
    return float4(uv.x, uv.y, 0.0f, as_type<float>(s.patch));
#endif
}
)MSL";

// kMeshShared with the payload's layout (MeshConfig::payload_front: scratch[] before entries[]); the back
// layout is the text as it always was (its mesh functions' library store keys unchanged).
const std::string& MeshShared(bool payload_front) {
    static const std::string back = kMeshShared;
    static const std::string front = [] {
        std::string s = kMeshShared;
        const std::string a = "    uint entries[kMaxMeshGroups];\n    uint scratch[32];\n";
        const std::string b = "    uint scratch[32];\n    uint entries[kMaxMeshGroups];\n";
        const size_t at = s.find(a);
        if (at != std::string::npos) s.replace(at, a.size(), b);
        return s;
    }();
    return payload_front ? front : back;
}

const char* KernelSource(bool payload_front) {
    auto make = [](bool f) {
        return std::string("#include <metal_stdlib>\nusing namespace metal;\nnamespace ps4tess {\n") + kCore + MeshShared(f) +
               "} // namespace ps4tess\nusing namespace ps4tess;\n" + kKernels + kObject;
    };
    static const std::string back = make(false), front = make(true);
    return payload_front ? front.c_str() : back.c_str();
}

bool MakeKernels(id<MTLDevice> device, Kernels* out, std::string* why, bool payload_front) {
    MTLCompileOptions* opts = [MTLCompileOptions new];
    // as the renderer's other libraries (ps4_gnm_draw.mm CompileOptions)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    opts.fastMathEnabled = NO;
#pragma clang diagnostic pop
    NSError* err = nil;
    id<MTLLibrary> lib = [device newLibraryWithSource:@(KernelSource(payload_front)) options:opts error:&err];
    if (!lib) {
        if (why) *why = err ? err.localizedDescription.UTF8String : "the tessellator library did not compile";
        return false;
    }
    id<MTLComputePipelineState> pso[6];
    const char* names[6] = {"ps4_tess_count",       "ps4_tess_offsets",       "ps4_tess_emit",
                            "ps4_tess_count_multi", "ps4_tess_offsets_multi", "ps4_tess_emit_multi"};
    for (int i = 0; i < 6; ++i) {
        id<MTLFunction> fn = [lib newFunctionWithName:@(names[i])];
        err = nil;
        pso[i] = fn ? [device newComputePipelineStateWithFunction:fn error:&err] : nil;
        if (!pso[i]) {
            if (why) *why = std::string(names[i]) + ": " + (err ? err.localizedDescription.UTF8String : "no function");
            return false;
        }
    }
    out->count = pso[0];
    out->offsets = pso[1];
    out->emit = pso[2];
    out->count_multi = pso[3];
    out->offsets_multi = pso[4];
    out->emit_multi = pso[5];
    out->object = [lib newFunctionWithName:@"ps4_tess_object"];
    return true;
}

// ---- the mesh function from the pull variant of a domain shader

namespace {

std::string Trim(const std::string& s) {
    const size_t b = s.find_first_not_of(" \t\n");
    if (b == std::string::npos) return {};
    const size_t e = s.find_last_not_of(" \t\n");
    return s.substr(b, e - b + 1);
}

// Entry point arguments: split at the commas outside <>, (), [].
std::vector<std::string> SplitArgs(const std::string& args) {
    std::vector<std::string> out;
    int depth = 0;
    size_t from = 0;
    for (size_t i = 0; i < args.size(); ++i) {
        const char c = args[i];
        if (c == '<' || c == '(' || c == '[') depth++;
        else if (c == '>' || c == ')' || c == ']') depth--;
        else if (c == ',' && depth == 0) {
            out.push_back(Trim(args.substr(from, i - from)));
            from = i + 1;
        }
    }
    const std::string last = Trim(args.substr(from));
    if (!last.empty()) out.push_back(last);
    return out;
}

// The declared name: the identifier at the end of the declaration.
std::string DeclName(const std::string& decl) {
    size_t e = decl.size();
    while (e > 0 && (isalnum((unsigned char)decl[e - 1]) || decl[e - 1] == '_')) --e;
    return decl.substr(e);
}

} // namespace

bool MakeMeshSource(const std::string& ds_pull, const MeshConfig& cfg, std::string* out, std::string* why) {
    auto fail = [&](const char* w) {
        if (why) *why = w;
        return false;
    };
    if (cfg.output == kPoints) return fail("point output (the mesh stage draws triangles)");
    const std::string head = "vertex main0_out main0(";
    const size_t entry = ds_pull.find(head);
    if (entry == std::string::npos || ds_pull.find(head, entry + 1) != std::string::npos)
        return fail("no single `vertex main0_out main0(` entry point");
    const size_t args_begin = entry + head.size();
    const size_t args_end = ds_pull.find(")\n{\n", args_begin);
    if (args_end == std::string::npos) return fail("entry point arguments not found");
    const std::string point_line = "    const float4 spvTessPoint = spvTessDomain[spvTessVertex];\n";
    const size_t body = args_end + 4;
    // the domain point read: the body's first statement, or after declarations the renderer put at
    // the function's start (the loop budget, ps4_gnm_loop_budget.h)
    const size_t point = ds_pull.find(point_line, body);
    if (point == std::string::npos || ds_pull.find(point_line, point + 1) != std::string::npos ||
        ds_pull.substr(body, point - body).find_first_of("{}") != std::string::npos)
        return fail("not a pull variant (no domain point read)");

    std::string helper_params, entry_args, call_args;
    const auto append = [](std::string& list, const std::string& item) {
        if (!list.empty()) list += ", ";
        list += item;
    };
    for (const std::string& a : SplitArgs(ds_pull.substr(args_begin, args_end - args_begin))) {
        const size_t attr = a.find("[[");
        const std::string decl = Trim(a.substr(0, attr));
        const std::string at = attr == std::string::npos ? "" : a.substr(attr);
        const std::string name = DeclName(decl);
        if (name == "spvTessDomain" || name == "spvTessVertex") continue;
        if (name.empty()) return fail("an entry point argument without a name");
        if (at.find("[[instance_id]]") != std::string::npos || at.find("[[base_instance]]") != std::string::npos) {
            append(helper_params, decl);
            append(call_args, "spvTessParams.base_instance");
            continue;
        }
        if (at.find("[[base_vertex]]") != std::string::npos) {
            append(helper_params, decl);
            append(call_args, "0u");
            continue;
        }
        if (at.find("[[stage_in]]") != std::string::npos || at.find("[[vertex_id]]") != std::string::npos ||
            at.find("amplification") != std::string::npos)
            return fail("a vertex-stage input the mesh stage does not have");
        if (at.find("[[buffer(20)]]") != std::string::npos || at.find("[[buffer(21)]]") != std::string::npos ||
            at.find("[[buffer(22)]]") != std::string::npos || at.find("[[buffer(23)]]") != std::string::npos)
            return fail("the domain shader binds a mesh tessellator buffer slot");
        append(helper_params, decl);
        append(entry_args, a);
        append(call_args, name);
    }
    append(helper_params, "float4 spvTessPoint");
    append(call_args, "ps4tess::MeshPoint(spvTessState, spvTessShared, spvTessV)");

    std::string src = ds_pull.substr(0, entry);
    src += "static inline main0_out spvTessDS(" + helper_params + ")\n{\n";
    src += ds_pull.substr(body, point - body);
    src += ds_pull.substr(point + point_line.size());
    char defs[256];
    snprintf(defs, sizeof(defs),
             "\n#define PS4TESS_DOMAIN %u\n#define PS4TESS_PARTITIONING %u\n#define PS4TESS_OUTPUT %u\n"
             "#define PS4TESS_MAX_V %u\n#define PS4TESS_MAX_P %u\n",
             cfg.domain, cfg.partitioning, cfg.output, cfg.max_v, MeshMaxPrimitives(cfg.max_v));
    src += defs;
    src += "namespace ps4tess {\n";
    src += kCore;
    src += MeshShared(cfg.payload_front);
    src += kMeshStage;
    src += "} // namespace ps4tess\n\n";
    std::string margs = "metal::mesh<main0_out, void, PS4TESS_MAX_V, PS4TESS_MAX_P, metal::topology::triangle> spvTessMesh, "
                        "const object_data ps4tess::Payload& spvTessPayload [[payload]]";
    if (!entry_args.empty()) margs += ", " + entry_args;
    margs += ", constant ps4tess::MeshParams& spvTessParams [[buffer(20)]], device atomic_uint* spvTessFeedback "
             "[[buffer(21)]], const device half* spvTessFactors [[buffer(22)]], const device uint* spvTessScratch "
             "[[buffer(23)]], uint spvTessTid "
             "[[thread_index_in_threadgroup]], uint spvTessGroup [[threadgroup_position_in_grid]]";
    if (cfg.capture)
        margs += ", device atomic_uint* spvTessCapture [[buffer(25)]], device float4* spvTessCaptured [[buffer(26)]]";
    src += "[[mesh]] void main0(" + margs + ")\n{\n";
    src += "    threadgroup ps4tess::MeshShared spvTessShared;\n"
           "    ps4tess::MeshState spvTessState;\n"
           "    ps4tess::MeshBegin(spvTessState, spvTessShared, spvTessPayload, spvTessFactors, spvTessFeedback, "
           "spvTessScratch, spvTessGroup, spvTessTid);\n"
           "    for (uint spvTessV = spvTessTid; spvTessV < spvTessState.num_vertices; spvTessV += ps4tess::kMeshThreads)\n"
           "        spvTessMesh.set_vertex(spvTessV, spvTessDS(" + call_args + "));\n"
           "    for (uint spvTessI = spvTessTid; spvTessI < spvTessState.num_indices; spvTessI += ps4tess::kMeshThreads)\n"
           "        spvTessMesh.set_index(spvTessI, uchar(spvTessShared.idx[spvTessI]));\n"
           "    if (spvTessTid == 0) spvTessMesh.set_primitive_count(spvTessState.num_indices / 3u);\n";
    if (cfg.capture)
        src += "    for (uint spvTessT = spvTessTid; spvTessT < spvTessState.num_indices / 3u; spvTessT += ps4tess::kMeshThreads) {\n"
               "        const uint spvTessSlot = atomic_fetch_add_explicit(&spvTessCapture[0], 1u, memory_order_relaxed);\n"
               "        if (spvTessSlot >= atomic_load_explicit(&spvTessCapture[1], memory_order_relaxed)) continue;\n"
               "        for (uint k = 0; k < 3u; ++k)\n"
               "            spvTessCaptured[spvTessSlot * 3u + k] = ps4tess::MeshPoint(spvTessState, spvTessShared, "
               "spvTessShared.idx[spvTessT * 3u + k]);\n"
               "    }\n";
    src += "}\n";
    *out = std::move(src);
    return true;
}

uint32_t PatchesPerObject(const MeshFeedback& fb) {
    uint32_t n = kObjectThreads;
    while (n > 1 && (uint64_t)n * fb.max_groups_per_patch > kMaxMeshGroups) n >>= 1;
    return n;
}

} // namespace ps4gnm_tess
