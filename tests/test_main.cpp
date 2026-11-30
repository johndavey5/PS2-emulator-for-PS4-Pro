// Unit/integration tests. MIPS test programs are cross-compiled with clang (see tests/mips).
#include "core/system.h"
#include "library/bios_scanner.h"
#include "library/fs_util.h"
#include "library/file_copier.h"
#include <chrono>
#include <thread>
#include "common/log.h"
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

static int g_failed = 0, g_passed = 0;
#define CHECK_EQ(a, b)                                                                              \
    do {                                                                                            \
        auto _a = (a); auto _b = (b);                                                               \
        if (_a != _b) {                                                                             \
            std::printf("  FAIL %s:%d: %s = 0x%llx, expected 0x%llx\n", __FILE__, __LINE__, #a,     \
                        (unsigned long long)_a, (unsigned long long)_b);                            \
            g_failed++;                                                                             \
        } else g_passed++;                                                                          \
    } while (0)

// ---- Reference results computed natively ----
static int fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
static unsigned crc32(const unsigned char* p, int n) {
    unsigned c = 0xFFFFFFFF;
    for (int i = 0; i < n; i++) { c ^= p[i]; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320 & -(c & 1)); }
    return ~c;
}
static std::vector<u32> expected_cputest() {
    std::vector<u32> r;
    const char* msg = "The quick brown fox jumps over the lazy dog";
    r.push_back(fib(20));
    r.push_back(crc32((const unsigned char*)msg, 43));
    int a = -1234567, b = 89;
    r.push_back((u32)(a / b));
    r.push_back((u32)(a % b));
    r.push_back((u32)a >> 7);
    r.push_back((u32)(a >> 7));
    unsigned long long x = 0x123456789ABCDEFULL, y = 0xFEDCBA987654321ULL, m = x * 3 + y;
    r.push_back((u32)m);
    r.push_back((u32)(m >> 32));
    r.push_back(0x56789ABC);
    r.push_back(0x1234);
    unsigned sum = 0;
    for (int k = 0; k < 16; k++) sum = sum * 31 + (unsigned char)(k * 7);
    r.push_back(sum);
    r.push_back(0xC0FFEE);
    return r;
}

static std::string g_data_dir;

static void test_ee_cpu() {
    std::printf("EE CPU (compiled C program)\n");
    std::vector<u8> elf;
    if (!fs::read_file(g_data_dir + "/cputest_ee.elf", elf)) { std::printf("  missing ELF\n"); g_failed++; return; }
    auto sys = std::make_unique<System>();
    CHECK_EQ(sys->load_elf(elf), true);
    sys->ee().cop0[EECpu::C0_STATUS] = 0;  // interrupts off
    u32 done = 0;
    for (int i = 0; i < 2000 && !done; i++) {
        sys->ee().run(10000);
        done = sys->bus().read<u32>(0x000FFFF0);
    }
    auto exp = expected_cputest();
    CHECK_EQ(done, (u32)exp.size());
    for (size_t i = 0; i < exp.size(); i++) CHECK_EQ(sys->bus().read<u32>(0x00100000 + i * 4), exp[i]);
}

static void test_ee_jit_program() {
    std::printf("EE JIT (compiled C program)\n");
    std::vector<u8> elf;
    if (!fs::read_file(g_data_dir + "/cputest_ee.elf", elf)) { g_failed++; return; }
    auto sys = std::make_unique<System>();
    CHECK_EQ(sys->ee().enable_jit(true), true);
    CHECK_EQ(sys->load_elf(elf), true);
    sys->ee().cop0[EECpu::C0_STATUS] = 0;
    u32 done = 0;
    for (int i = 0; i < 2000 && !done; i++) {
        sys->ee().run(10000);
        done = sys->bus().read<u32>(0x000FFFF0);
    }
    auto exp = expected_cputest();
    CHECK_EQ(done, (u32)exp.size());
    for (size_t i = 0; i < exp.size(); i++) CHECK_EQ(sys->bus().read<u32>(0x00100000 + i * 4), exp[i]);
}

// Differential test: random instruction sequences must behave identically under the
// interpreter and the recompiler.
static void test_ee_jit_fuzz() {
    std::printf("EE JIT vs interpreter (random programs)\n");
    u32 seed = 12345;
    auto rnd = [&]() { seed = seed * 1103515245u + 12345u; return (seed >> 8) & 0xFFFFFF; };
    int mismatches = 0;
    const int kPrograms = 1000, kLen = 300;
    for (int prog = 0; prog < kPrograms && mismatches < 3; prog++) {
        std::vector<u32> code;
        auto R = [&]() { return (u32)(rnd() % 32); };
        auto Rnz = [&]() { return (u32)(1 + rnd() % 31); };
        for (int i = 0; i < kLen; i++) {
            u32 rs = R(), rt = R(), rd = Rnz(), sa = rnd() % 32, imm = rnd() & 0xFFFF;
            u32 k = rnd() % 40;
            u32 op;
            if (k < 14) {  // SPECIAL ALU / shifts
                static const u32 f[] = {0x00, 0x02, 0x03, 0x04, 0x06, 0x07, 0x0A, 0x0B, 0x10, 0x12, 0x14, 0x16, 0x17,
                                        0x21, 0x23, 0x24, 0x25, 0x26, 0x27, 0x2A, 0x2B, 0x2D, 0x2F, 0x38, 0x3A, 0x3B,
                                        0x3C, 0x3E, 0x3F, 0x18, 0x19, 0x1A, 0x1B, 0x11, 0x13};
                op = (rs << 21) | (rt << 16) | (rd << 11) | (sa << 6) | f[rnd() % (sizeof(f) / 4)];
            } else if (k < 22) {  // immediates
                static const u32 o[] = {0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x19};
                op = (o[rnd() % 8] << 26) | (rs << 21) | (Rnz() << 16) | imm;
            } else if (k < 30) {  // loads/stores relative to r30 (points at a data area)
                static const u32 o[] = {0x20, 0x21, 0x23, 0x24, 0x25, 0x27, 0x37, 0x28, 0x29, 0x2B, 0x3F};
                u32 opc = o[rnd() % 11];
                u32 size = (opc == 0x37 || opc == 0x3F) ? 8 : (opc == 0x21 || opc == 0x25 || opc == 0x29) ? 2 :
                           (opc == 0x20 || opc == 0x24 || opc == 0x28) ? 1 : 4;
                u32 off = (rnd() % 256) & ~(size - 1);
                u32 t = (opc >= 0x28) ? R() : Rnz();
                if (t == 30) t = 29;
                op = (opc << 26) | (30u << 21) | (t << 16) | off;
            } else if (k < 34 && i < kLen - 10) {  // forward branches (incl. likely), delay slot follows
                static const u32 o[] = {0x04, 0x05, 0x06, 0x07, 0x14, 0x15, 0x16, 0x17};
                u32 dist = 1 + rnd() % 8;
                op = (o[rnd() % 8] << 26) | (rs << 21) | (rt << 16) | dist;
                code.push_back(op);
                i++;
                op = (0x09u << 26) | (rs << 21) | (Rnz() << 16) | (imm & 0xFF);  // ADDIU in delay slot
            } else if (k < 36) {  // MMI fallback ops: PADDW, PAND, PEXTLW, MULT1, MADD
                static const u32 mmi[] = {(0x1Cu << 26) | (0x00 << 6) | 0x08, (0x1Cu << 26) | (0x12 << 6) | 0x09,
                                          (0x1Cu << 26) | (0x12 << 6) | 0x08, (0x1Cu << 26) | 0x18, (0x1Cu << 26) | 0x00};
                op = mmi[rnd() % 5] | (rs << 21) | (rt << 16) | (rd << 11);
            } else {
                op = (0x09u << 26) | (rs << 21) | (Rnz() << 16) | imm;
                if (((op >> 16) & 31) == 30) op &= ~(30u << 16);
            }
            // never clobber the data pointer r30
            if (((op >> 26) == 0 || (op >> 26) == 0x1C) && ((op >> 11) & 31) == 30) op &= ~(31u << 11), op |= 1u << 11;
            if (((op >> 26) >= 0x09 && (op >> 26) <= 0x19) && ((op >> 16) & 31) == 30) op &= ~(31u << 16), op |= 2u << 16;
            code.push_back(op);
        }
        code.push_back(0x1000FFFF);  // b .
        code.push_back(0);

        auto run = [&](bool jit, std::vector<u64>& regs, std::vector<u8>& data) {
            auto sys = std::make_unique<System>();
            if (jit) sys->ee().enable_jit(true);
            for (size_t i = 0; i < code.size(); i++) sys->bus().write<u32>(0x00010000 + i * 4, code[i]);
            u32 s2 = (u32)prog * 7919u;
            for (int r = 1; r < 32; r++) { s2 = s2 * 1103515245u + 12345u; sys->ee().gpr[r].d[0] = ((u64)s2 << 32) | (s2 * 2654435761u); }
            sys->ee().gpr[30].d[0] = 0x00200000;
            for (int i = 0; i < 512; i++) sys->bus().write<u8>(0x00200000 + i, (u8)(i * 37 + prog));
            sys->ee().cop0[EECpu::C0_STATUS] = 0;
            sys->ee().set_pc(0x00010000);
            for (int i = 0; i < 20; i++) sys->ee().run(1000);
            regs.clear();
            for (int r = 0; r < 32; r++) { regs.push_back(sys->ee().gpr[r].d[0]); regs.push_back(sys->ee().gpr[r].d[1]); }
            regs.push_back(sys->ee().hi.d[0]); regs.push_back(sys->ee().lo.d[0]);
            regs.push_back(sys->ee().hi.d[1]); regs.push_back(sys->ee().lo.d[1]);
            data.assign(512, 0);
            for (int i = 0; i < 512; i++) data[i] = sys->bus().read<u8>(0x00200000 + i);
        };
        std::vector<u64> ri, rj;
        std::vector<u8> di, dj;
        run(false, ri, di);
        run(true, rj, dj);
        if (ri != rj || di != dj) {
            mismatches++;
            std::printf("  program %d mismatch\n", prog);
            for (size_t k = 0; k < ri.size(); k++)
                if (ri[k] != rj[k]) std::printf("    slot %zu: interp %016llx jit %016llx\n", k, (unsigned long long)ri[k], (unsigned long long)rj[k]);
            if (di != dj) std::printf("    memory differs\n");
        }
    }
    CHECK_EQ(mismatches, 0);
}

static void test_iop_cpu() {
    std::printf("IOP CPU (compiled C program)\n");
    std::vector<u8> elf;
    if (!fs::read_file(g_data_dir + "/cputest_iop.elf", elf)) { std::printf("  missing ELF\n"); g_failed++; return; }
    auto sys = std::make_unique<System>();
    Iop& iop = sys->iop();
    auto r32 = [&](size_t o) { u32 v; std::memcpy(&v, &elf[o], 4); return v; };
    u32 entry = r32(24), phoff = r32(28);
    u16 phnum; std::memcpy(&phnum, &elf[44], 2);
    for (int i = 0; i < phnum; i++) {
        size_t ph = phoff + i * 32;
        if (r32(ph) != 1) continue;
        u32 off = r32(ph + 4), va = r32(ph + 8), fsz = r32(ph + 16), msz = r32(ph + 20);
        for (u32 b = 0; b < msz; b++) iop.write8(va + b, b < fsz ? elf[off + b] : 0);
    }
    iop.cpu().set_pc(entry);
    iop.cpu().cop0[12] = 0;
    u32 done = 0;
    for (int i = 0; i < 2000 && !done; i++) {
        iop.cpu().run(10000);
        done = iop.read32(0x000FFFF0);
    }
    auto exp = expected_cputest();
    CHECK_EQ(done, (u32)exp.size());
    for (size_t i = 0; i < exp.size(); i++) CHECK_EQ(iop.read32(0x00100000 + i * 4), exp[i]);
}

static void load_iop_elf(Iop& iop, const std::vector<u8>& elf) {
    auto r32 = [&](size_t o) { u32 v; std::memcpy(&v, &elf[o], 4); return v; };
    u32 entry = r32(24), phoff = r32(28);
    u16 phnum; std::memcpy(&phnum, &elf[44], 2);
    for (int i = 0; i < phnum; i++) {
        size_t ph = phoff + i * 32;
        if (r32(ph) != 1) continue;
        u32 off = r32(ph + 4), va = r32(ph + 8), fsz = r32(ph + 16), msz = r32(ph + 20);
        for (u32 b = 0; b < msz; b++) iop.write8(va + b, b < fsz ? elf[off + b] : 0);
    }
    iop.cpu().set_pc(entry);
    iop.cpu().cop0[12] = 0;
}

static void test_iop_jit_program() {
    std::printf("IOP JIT (compiled C program)\n");
    std::vector<u8> elf;
    if (!fs::read_file(g_data_dir + "/cputest_iop.elf", elf)) { g_failed++; return; }
    auto sys = std::make_unique<System>();
    Iop& iop = sys->iop();
    CHECK_EQ(iop.cpu().enable_jit(&iop, true), true);
    load_iop_elf(iop, elf);
    u32 done = 0;
    for (int i = 0; i < 2000 && !done; i++) { iop.cpu().run(10000); done = iop.read32(0x000FFFF0); }
    auto exp = expected_cputest();
    CHECK_EQ(done, (u32)exp.size());
    for (size_t i = 0; i < exp.size(); i++) CHECK_EQ(iop.read32(0x00100000 + i * 4), exp[i]);
}

static void test_iop_jit_fuzz() {
    std::printf("IOP JIT vs interpreter (random programs)\n");
    u32 seed = 777;
    auto rnd = [&]() { seed = seed * 1103515245u + 12345u; return (seed >> 8) & 0xFFFFFF; };
    int mismatches = 0;
    for (int prog = 0; prog < 600 && mismatches < 3; prog++) {
        std::vector<u32> code;
        auto R = [&]() { u32 r = rnd() % 32; return r == 30 ? 29u : r; };
        auto Rnz = [&]() { u32 r = 1 + rnd() % 31; return r == 30 ? 29u : r; };
        for (int i = 0; i < 250; i++) {
            u32 k = rnd() % 40, rs = R(), rt = R(), rd = Rnz(), sa = rnd() % 32, imm = rnd() & 0xFFFF, op;
            if (k < 14) {
                static const u32 f[] = {0x00, 0x02, 0x03, 0x04, 0x06, 0x07, 0x10, 0x12, 0x11, 0x13, 0x21, 0x23, 0x24,
                                        0x25, 0x26, 0x27, 0x2A, 0x2B, 0x18, 0x19, 0x1A, 0x1B};
                op = (rs << 21) | (rt << 16) | (rd << 11) | (sa << 6) | f[rnd() % (sizeof(f) / 4)];
            } else if (k < 22) {
                static const u32 o[] = {0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F};
                op = (o[rnd() % 7] << 26) | (rs << 21) | (Rnz() << 16) | imm;
            } else if (k < 32) {  // loads/stores off r30, deliberately creating load-use hazards
                static const u32 o[] = {0x20, 0x21, 0x23, 0x24, 0x25, 0x28, 0x29, 0x2B, 0x22, 0x26};
                u32 opc = o[rnd() % 10];
                u32 size = (opc == 0x23 || opc == 0x2B) ? 4 : (opc == 0x21 || opc == 0x25 || opc == 0x29) ? 2 : 1;
                u32 off = (rnd() % 256) & ~(size - 1);
                op = (opc << 26) | (30u << 21) | ((opc >= 0x28 ? R() : Rnz()) << 16) | off;
            } else if (k < 36 && i < 240) {
                static const u32 o[] = {0x04, 0x05, 0x06, 0x07};
                op = (o[rnd() % 4] << 26) | (rs << 21) | (rt << 16) | (1 + rnd() % 8);
                code.push_back(op);
                i++;
                op = (0x09u << 26) | (rs << 21) | (Rnz() << 16) | (imm & 0xFF);
            } else {
                op = (0x09u << 26) | (rs << 21) | (Rnz() << 16) | imm;
            }
            code.push_back(op);
        }
        code.push_back(0x1000FFFF);
        code.push_back(0);
        auto run = [&](bool jit, std::vector<u32>& regs, std::vector<u8>& data) {
            auto sys = std::make_unique<System>();
            Iop& iop = sys->iop();
            if (jit) iop.cpu().enable_jit(&iop, true);
            for (size_t i = 0; i < code.size(); i++) iop.write32(0x00010000 + i * 4, code[i]);
            u32 s2 = prog * 31337u;
            for (int r = 1; r < 32; r++) { s2 = s2 * 1103515245u + 12345u; iop.cpu().gpr[r] = s2; }
            iop.cpu().gpr[30] = 0x00080000;
            for (int i = 0; i < 512; i++) iop.write8(0x00080000 + i, (u8)(i * 13 + prog));
            iop.cpu().cop0[12] = 0;
            iop.cpu().set_pc(0x00010000);
            for (int i = 0; i < 20; i++) iop.cpu().run(1000);
            regs.assign(iop.cpu().gpr, iop.cpu().gpr + 32);
            regs.push_back(iop.cpu().hi);
            regs.push_back(iop.cpu().lo);
            data.assign(512, 0);
            for (int i = 0; i < 512; i++) data[i] = iop.read8(0x00080000 + i);
        };
        std::vector<u32> ri, rj;
        std::vector<u8> di, dj;
        run(false, ri, di);
        run(true, rj, dj);
        if (ri != rj || di != dj) {
            mismatches++;
            std::printf("  program %d mismatch\n", prog);
            for (size_t k = 0; k < ri.size(); k++)
                if (ri[k] != rj[k]) std::printf("    reg %zu: interp %08x jit %08x\n", k, ri[k], rj[k]);
            if (di != dj) std::printf("    memory differs\n");
        }
    }
    CHECK_EQ(mismatches, 0);
}

static void test_gs() {
    std::printf("GS: swizzle round trip, sprite, triangle, texture\n");
    Intc intc;
    GS gs(intc);
    // Every format: write then read back a gradient.
    for (u32 psm : {GS::PSMCT32, GS::PSMCT16, GS::PSMCT16S, GS::PSMT8, GS::PSMT4, GS::PSMZ32, GS::PSMZ16}) {
        bool ok = true;
        u32 mask = psm == GS::PSMT4 ? 0xF : (psm == GS::PSMT8 ? 0xFF : (psm == GS::PSMCT16 || psm == GS::PSMCT16S || psm == GS::PSMZ16 ? 0xFFFF : 0xFFFFFFFF));
        for (u32 y = 0; y < 64; y++)
            for (u32 x = 0; x < 128; x++) gs.write_pixel(psm, 0, 2, x, y, (x * 7 + y * 13) & mask);
        for (u32 y = 0; y < 64 && ok; y++)
            for (u32 x = 0; x < 128 && ok; x++) ok = gs.read_pixel(psm, 0, 2, x, y) == ((x * 7 + y * 13) & mask);
        CHECK_EQ(ok, true);
    }
    // PSMCT32 swizzle: the first 8x8 block's pixel (1,0) is word 1, pixel (0,1) is word 2.
    CHECK_EQ(GS::addr32(0, 1, 1, 0), 1u);
    CHECK_EQ(GS::addr32(0, 1, 0, 1), 2u);
    CHECK_EQ(GS::addr32(0, 1, 8, 0), 64u);   // block 1
    CHECK_EQ(GS::addr32(0, 1, 0, 8), 128u);  // block 2

    gs.reset();
    // Frame: FBP=0, FBW=10 (640px), PSMCT32; scissor 0..639 x 0..447; no Z test.
    gs.write_reg(0x4C, (10ull << 16));
    gs.write_reg(0x40, (639ull << 16) | (447ull << 48));
    gs.write_reg(0x18, 0);
    gs.write_reg(0x47, 0x30000);  // TEST: ZTE=1, ZTST=always
    gs.write_reg(0x4E, (1ull << 32) | 100);  // ZBUF: masked
    // Sprite (PRIM=6) from (10,10) to (20,20) red
    gs.write_reg(0x00, 6);
    gs.write_reg(0x01, 0x800000FFull);
    gs.write_reg(0x05, (10 << 4) | ((u64)(10 << 4) << 16));
    gs.write_reg(0x05, (20 << 4) | ((u64)(20 << 4) << 16));
    CHECK_EQ(gs.read_pixel(GS::PSMCT32, 0, 10, 15, 15), 0x800000FFu);
    CHECK_EQ(gs.read_pixel(GS::PSMCT32, 0, 10, 20, 15), 0u);  // right edge exclusive
    CHECK_EQ(gs.read_pixel(GS::PSMCT32, 0, 10, 9, 15), 0u);
    // Gouraud triangle
    gs.write_reg(0x00, 3 | 8);
    gs.write_reg(0x01, 0x800000FFull); gs.write_reg(0x05, (100 << 4) | ((u64)(100 << 4) << 16));
    gs.write_reg(0x01, 0x8000FF00ull); gs.write_reg(0x05, (200 << 4) | ((u64)(100 << 4) << 16));
    gs.write_reg(0x01, 0x80FF0000ull); gs.write_reg(0x05, (100 << 4) | ((u64)(200 << 4) << 16));
    u32 c = gs.read_pixel(GS::PSMCT32, 0, 10, 120, 120);
    CHECK_EQ((c & 0xFF) > 0x80, true);   // near the red vertex
    CHECK_EQ(gs.read_pixel(GS::PSMCT32, 0, 10, 180, 180), 0u);  // outside the hypotenuse

    // Host->local upload of a 8x8 texture (PSMCT32 at block 0x2000) then textured sprite (decal).
    gs.write_reg(0x50, ((u64)0x2000 << 32) | (1ull << 48) | ((u64)GS::PSMCT32 << 56));
    gs.write_reg(0x51, 0);
    gs.write_reg(0x52, 8 | (8ull << 32));
    gs.write_reg(0x53, 0);
    for (int i = 0; i < 32; i++) {
        u32 p0 = 0xFF00FF00u + i * 2, p1 = 0xFF00FF00u + i * 2 + 1;
        gs.write_hwreg(p0 | ((u64)p1 << 32));
    }
    CHECK_EQ(gs.read_pixel(GS::PSMCT32, 0x2000, 1, 3, 2), 0xFF00FF00u + 19);
    // TEX0: TBP=0x2000, TBW=1, PSM=CT32, TW=TH=3, TCC=1, TFX=decal
    u64 tex0 = 0x2000 | (1ull << 14) | (3ull << 26) | (3ull << 30) | (1ull << 34) | (1ull << 35);
    gs.write_reg(0x06, tex0);
    gs.write_reg(0x00, 6 | 0x10 | 0x100);  // sprite, TME, FST (UV)
    gs.write_reg(0x03, 0); gs.write_reg(0x05, (300 << 4) | ((u64)(300 << 4) << 16));
    gs.write_reg(0x03, (8 << 4) | ((u64)(8 << 4) << 16)); gs.write_reg(0x05, (308 << 4) | ((u64)(308 << 4) << 16));
    CHECK_EQ(gs.read_pixel(GS::PSMCT32, 0, 10, 303, 302), 0xFF00FF00u + 19);
}

static void test_bios_scanner() {
    std::printf("BIOS identification\n");
    std::vector<u8> rom(4 * 1024 * 1024, 0);
    // ROMDIR at 0x2700: RESET, ROMDIR, EXTINFO, ROMVER entries
    auto entry = [&](u32 off, const char* name, u32 size) {
        std::memcpy(&rom[off], name, std::strlen(name));
        std::memcpy(&rom[off + 12], &size, 4);
    };
    entry(0x2700, "RESET", 0x2700);
    entry(0x2710, "ROMDIR", 0x50);
    entry(0x2720, "EXTINFO", 0x10);
    entry(0x2730, "ROMVER", 0x10);
    u32 romver_off = 0x2700 + 0x50 + 0x10;
    std::memcpy(&rom[romver_off], "0220AC20060905", 14);
    std::string path = "/tmp/ps2emu_test_bios.bin";
    fs::write_file(path, rom.data(), rom.size());
    BiosInfo info;
    CHECK_EQ(identify_bios(path, info), true);
    CHECK_EQ(info.version == "2.20", true);
    CHECK_EQ(info.region == "USA", true);
    CHECK_EQ(info.date == "2006-09-05", true);
    std::remove(path.c_str());
}

static void test_file_copier() {
    std::printf("File manager: classify + copy\n");
    std::string dir = "/tmp/ps2emu_copier_test";
    fs::make_dirs(dir + "/dst");
    // BIOS-like file
    std::vector<u8> rom(4 * 1024 * 1024, 0);
    auto entry = [&](u32 off, const char* name, u32 size) {
        std::memcpy(&rom[off], name, std::strlen(name));
        std::memcpy(&rom[off + 12], &size, 4);
    };
    entry(0x2700, "RESET", 0x2700); entry(0x2710, "ROMDIR", 0x50); entry(0x2720, "EXTINFO", 0x10); entry(0x2730, "ROMVER", 0x10);
    std::memcpy(&rom[0x2760], "0160EC20010704", 14);
    fs::write_file(dir + "/bios.bin", rom.data(), rom.size());
    fs::write_file(dir + "/notes.txt", "hi", 2);
    std::string detail;
    CHECK_EQ((int)classify_file(dir + "/bios.bin", &detail), (int)FileKind::Bios);
    CHECK_EQ(detail == "Europe v1.60 (2001-07-04)", true);
    CHECK_EQ((int)classify_file(dir + "/notes.txt"), (int)FileKind::Other);

    FileCopier copier;
    std::string err, msg;
    CHECK_EQ(copier.start({{dir + "/bios.bin", dir + "/dst/bios.bin"}}, err), true);
    for (int i = 0; i < 500 && !copier.take_finished(msg); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK_EQ(msg == "Done: 1 file(s) copied.", true);
    std::vector<u8> back;
    CHECK_EQ(fs::read_file(dir + "/dst/bios.bin", back) && back == rom, true);
    CHECK_EQ(fs::exists(dir + "/dst/bios.bin.part"), false);
    (void)!std::system(("rm -rf " + dir).c_str());
}

static void test_vu() {
    std::printf("VU0 macro + VU1 micro\n");
    VU vu(1);
    // VF1 = (1,2,3,4), VF2 = (10,20,30,40); micro: ADD.xyzw VF3, VF1, VF2 ; NOP[E] ; NOP
    auto setf = [&](int r, float a, float b, float c, float d) { float f[4] = {a, b, c, d}; std::memcpy(&vu.vf[r], f, 16); };
    setf(1, 1, 2, 3, 4);
    setf(2, 10, 20, 30, 40);
    u32 prog[6] = {
        0x8000033C,                                     // lower: NOP
        (0xFu << 21) | (2u << 16) | (1u << 11) | (3u << 6) | 0x28,  // upper: ADD.xyzw vf3, vf1, vf2
        0x8000033C, 0x400002FF | 0,                     // lower NOP, upper NOP with E bit
        0x8000033C, 0x000002FF,
    };
    // Upper NOP is 0x2FF (special 0x2F); set E bit (bit 30) on the second pair.
    prog[3] = 0x400002FF;
    prog[5] = 0x000002FF;
    std::memcpy(vu.code(), prog, sizeof(prog));
    vu.start(0);
    vu.run(100);
    CHECK_EQ(vu.running(), false);
    float out[4];
    std::memcpy(out, &vu.vf[3], 16);
    CHECK_EQ(out[0] == 11.0f && out[1] == 22.0f && out[2] == 33.0f && out[3] == 44.0f, true);
}

int main(int argc, char** argv) {
    plog::set_level(plog::Level::Warn);
    g_data_dir = argc > 1 ? argv[1] : "mips";
    test_ee_cpu();
    test_ee_jit_program();
    test_ee_jit_fuzz();
    test_iop_cpu();
    test_iop_jit_program();
    test_iop_jit_fuzz();
    test_gs();
    test_bios_scanner();
    test_vu();
    test_file_copier();
    std::printf("\n%d passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}
