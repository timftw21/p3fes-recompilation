// PS2All's depth and fog reach FTOI4 after a chain of rounded operations.
// SM5 has no VU rounding mode. These value-only operations follow cpu/ps2float.cpp
// (F-ADD-ALIGN, F-MUL and F-DIV). Inputs and results are single precision.
// See knowledge/fp_semantics.md for the hardware evidence and its limits.
uint vu_pack(uint s, int e, uint m)
{
    if (e <= 0) return s;
    if (e > 255) return s | 0x7fffffffu;
    return s | (uint(e) << 23) | (m & 0x7fffffu);
}

float vu_add(float a, float b)
{
    uint x = asuint(a), y = asuint(b);
    if ((x & 0x7fffffffu) < (y & 0x7fffffffu)) { x = asuint(b); y = asuint(a); }
    uint ex = (x >> 23) & 255u, ey = (y >> 23) & 255u;
    if (!ex) return asfloat(x & y & 0x80000000u);
    // Keep one bit below the smaller operand's aligned significand.
    uint large = ((x & 0x7fffffu) | 0x800000u) << 1;
    uint small = ey ? (((y & 0x7fffffu) | 0x800000u) << 1) >> min(ex - ey, 25u) : 0u;
    uint sum = ((x ^ y) >> 31) ? large - small : large + small;
    if (!sum) return 0.0;
    uint top = firstbithigh(sum);
    uint m = (sum << (25u - top)) >> 2;
    int e = int(ex + top) - 24;
    uint s = x & 0x80000000u;
    return asfloat(e <= 0 ? s | (m & 0x7fffffu) : vu_pack(s, e, m));
}

// One carry-save stage. X holds the sum bits and Y the carries.
uint2 vu_columns(uint a, uint b, uint c)
{
    return uint2(a ^ b ^ c, ((a & b) | ((a ^ b) & c)) << 1);
}

// Only the first eight radix-four digits can affect the carry at column 15.
// Called only when losing it could change a retained product bit.
uint vu_lost_carry(uint a, uint b, uint product)
{
    uint row[8], correction[8];
    [unroll] for (uint i = 0; i < 8; ++i) {
        uint shift = i * 2;
        uint group = ((b << 1) >> shift) & 7;
        int digit = int((group & 1) + ((group >> 1) & 1)) - int((group >> 2) * 2);
        uint magnitude = a * uint(abs(digit));
        row[i] = (digit < 0 ? ~magnitude : magnitude) << shift;
        correction[i] = digit < 0 ? 1u << shift : 0;
    }
    uint2 low = vu_columns(row[1], row[2], row[3]);
    uint2 high = vu_columns(row[4] & ~0x7ffu, row[5] & ~0xfffu, row[6]);
    high.y |= correction[6] | (row[5] & 0x800u);
    row[7] |= correction[5] + (row[5] & 0x400u);
    uint2 left = vu_columns(row[0], low.x, low.y);
    uint2 right = vu_columns(row[7], high.x, high.y);
    uint2 mid = vu_columns(left.y, right.x, right.y);
    uint2 last = vu_columns(left.x, mid.x, mid.y);
    return (product ^ last.x ^ (last.y + correction[7])) & 0x8000u;
}

float vu_mul(float a, float b)
{
    uint x = asuint(a), y = asuint(b), s = (x ^ y) & 0x80000000u;
    uint ex = (x >> 23) & 255u, ey = (y >> 23) & 255u;
    if (!ex || !ey) return asfloat(s);
    uint mx = (x & 0x7fffffu) | 0x800000u, my = (y & 0x7fffffu) | 0x800000u;
    // Split at bit 12 to obtain the high 24 bits without a 64-bit multiply.
    uint lx = mx & 4095u, ly = my & 4095u, hx = mx >> 12, hy = my >> 12;
    uint low = mx * my;
    uint high = hx * hy + ((lx * hy + hx * ly + ((lx * ly) >> 12)) >> 12);
    [branch] if ((low & 0x7fffffu) < 0x8000u && (my & 0xffffu)) {
        uint lost = vu_lost_carry(mx, my, low);
        high -= uint((low & 0xffffffu) < lost);
        low -= lost;
    }
    bool carry = high >= 0x800000u;
    uint m = carry ? high : (high << 1) | ((low >> 23) & 1u);
    return asfloat(vu_pack(s, int(ex + ey) - 127 + int(carry), m));
}

// FDIV selects its next signed digit from the still separate carry and sum.
float vu_div(float a, float b)
{
    uint x = asuint(a), y = asuint(b), s = (x ^ y) & 0x80000000u;
    uint ex = (x >> 23) & 255u, ey = (y >> 23) & 255u;
    if (!ey) return asfloat(s | 0x7fffffffu);
    if (!ex) return asfloat(s);
    uint2 rem = uint2(((x & 0x7fffffu) | 0x800000u) << 2, 0);
    uint term = ((y & 0x7fffffu) | 0x800000u) << 2, q = 0;
    int digit = 1;
    // Only the first 24 digits need a successor. Expose the fixed dependency chain to the GPU.
    [unroll] for (int i = 0; i < 24; ++i) {
        q = (q << 1) + uint(digit);
        uint2 next = vu_columns(rem.x, rem.y + uint(digit > 0), digit > 0 ? ~term : digit < 0 ? term : 0);
        uint2 r = digit ? next : rem;
        int estimate = asint(((r.x & 0xff000000u) + r.y) | (r.x & 0xffffffu));
        rem = next << 1;
        digit = estimate >= (1 << 23) ? 1 : estimate < -(1 << 24) ? -1 : 0;
    }
    q = (q << 1) + uint(digit);
    bool carry = q >= 0x1000000u;
    return asfloat(vu_pack(s, int(ex) - int(ey) + 126 + int(carry), carry ? q >> 1 : q));
}

// The GS truncates eight bits from vu_mul(1.0, q). A missing Booth carry lowers this product by
// one ULP, so it can change the retained bits only on a boundary. With the low byte of q zero
// and the multiplicand's low 16 bits zero, the eight Booth rows reduce to the sign of digit 4
// or the XOR of digit 5's sign and the correction for digit 7 (groups 4, 5 and 6).
float vu_gs_q(float q)
{
    uint bits = asuint(q);
    uint group = (bits >> 13) & 7u;
    bool drop = (bits & 0x200u) || (((bits & 0x800u) != 0u) != (group >= 4u && group < 7u));
    return asfloat((bits - uint(drop)) & 0xffffff00u);
}

// MULA.w starts with the translation. Each following product is rounded
// before it is added to the accumulator.
float vu_transform(float4 axis, float3 p)
{
    float value = axis.w;
    [loop] for (uint i = 0; i < 3; ++i)
        value = vu_add(value, vu_mul(axis[i], p[i]));
    return value;
}
