#pragma once

#include <windows.h>
#include <tlhelp32.h>

#include <cstdint>
#include <cstring>
#include <vector>

namespace nsm::dwm {

// Minimal, self-contained x64 5-byte relay-trampoline inline hooker.
// Allocates trampoline/relay memory within +-2GB of the target module so
// RIP-relative instructions in stolen prologues relocate cleanly.
class InlineHook {
public:
    struct DecodedInsn {
        uint8_t length = 0;
        bool hasRipRel = false;
        uint8_t ripDispOffset = 0; // byte offset of the int32 disp from start of insn
        bool isRelBranch = false;  // E8 call rel32 / E9 jmp rel32
        bool unsupported = false;  // short branch or unknown opcode
    };

    static DecodedInsn DecodeX64Insn(const uint8_t* p) {
        DecodedInsn out{};
        const uint8_t* cur = p;
        bool operand66 = false;
        bool rexW = false;

        // 1. Legacy prefixes
        for (int i = 0; i < 4; ++i) {
            const uint8_t b = *cur;
            if (b == 0x66) { operand66 = true; ++cur; }
            else if (b == 0x67 || b == 0xF0 || b == 0xF2 || b == 0xF3 ||
                     b == 0x26 || b == 0x2E || b == 0x36 || b == 0x3E ||
                     b == 0x64 || b == 0x65) { ++cur; }
            else break;
        }

        // 2. REX prefix (0x40..0x4F)
        if ((*cur & 0xF0) == 0x40) {
            rexW = ((*cur & 0x08) != 0);
            ++cur;
        }

        // Handle VEX2 (0xC5) / VEX3 (0xC4)
        bool isVex = false;
        uint8_t vexMap = 1;
        if (*cur == 0xC5) {
            isVex = true;
            cur += 2;
        } else if (*cur == 0xC4) {
            isVex = true;
            vexMap = cur[1] & 0x1F;
            rexW = (cur[2] & 0x80) != 0;
            cur += 3;
        }

        auto parseModRm = [&](const uint8_t* m) -> const uint8_t* {
            const uint8_t modrm = *m++;
            const uint8_t mod = (modrm >> 6) & 3;
            const uint8_t rm = modrm & 7;
            if (mod != 3 && rm == 4) {
                // SIB byte
                const uint8_t sib = *m++;
                if (mod == 0 && (sib & 7) == 5) {
                    m += 4; // disp32
                }
            }
            if (mod == 0 && rm == 5) {
                out.hasRipRel = true;
                out.ripDispOffset = static_cast<uint8_t>(m - p);
                m += 4;
            } else if (mod == 1) {
                m += 1;
            } else if (mod == 2) {
                m += 4;
            }
            return m;
        };

        if (isVex) {
            const uint8_t op = *cur++;
            cur = parseModRm(cur);
            if (vexMap == 3 || op == 0xC2 || op == 0xC6) cur += 1;
            out.length = static_cast<uint8_t>(cur - p);
            return out;
        }

        const uint8_t op = *cur++;

        // 2-byte / 3-byte 0x0F opcodes
        if (op == 0x0F) {
            const uint8_t op2 = *cur++;
            if (op2 == 0x38 || op2 == 0x3A) {
                ++cur; // op3
                cur = parseModRm(cur);
                if (op2 == 0x3A) cur += 1; // imm8
                out.length = static_cast<uint8_t>(cur - p);
                return out;
            }
            // Jcc rel32 (0F 80..8F)
            if (op2 >= 0x80 && op2 <= 0x8F) {
                out.hasRipRel = true;
                out.isRelBranch = true;
                out.ripDispOffset = static_cast<uint8_t>(cur - p);
                cur += 4;
                out.length = static_cast<uint8_t>(cur - p);
                return out;
            }
            // Standard 0F instructions with ModRM (movups, movaps, movss, movsd, comiss, movzx, movsx, cmov, nop, etc.)
            if ((op2 >= 0x10 && op2 <= 0x1F) || (op2 >= 0x28 && op2 <= 0x2F) ||
                (op2 >= 0x40 && op2 <= 0x7F) || (op2 >= 0x90 && op2 <= 0x9F) ||
                (op2 >= 0xA3 && op2 <= 0xAF) || (op2 >= 0xB0 && op2 <= 0xBF) ||
                (op2 >= 0xC0 && op2 <= 0xC7) || (op2 >= 0xD0 && op2 <= 0xFE)) {
                cur = parseModRm(cur);
                if (op2 == 0x70 || op2 == 0x71 || op2 == 0x72 || op2 == 0x73 ||
                    op2 == 0xA4 || op2 == 0xAC || op2 == 0xBA || op2 == 0xC2 ||
                    op2 == 0xC4 || op2 == 0xC5 || op2 == 0xC6) {
                    cur += 1; // imm8
                }
                out.length = static_cast<uint8_t>(cur - p);
                return out;
            }
            out.unsupported = true;
            return out;
        }

        // Single-byte opcodes
        // PUSH / POP reg (50..5F), NOP (90), RET (C3)
        if ((op >= 0x50 && op <= 0x5F) || op == 0x90 || op == 0x99 || op == 0xC3 || op == 0xCC) {
            out.length = static_cast<uint8_t>(cur - p);
            return out;
        }

        // Short branches (70..7F, EB, E0..E3) — unsafe to relocate verbatim
        if ((op >= 0x70 && op <= 0x7F) || op == 0xEB || (op >= 0xE0 && op <= 0xE3)) {
            out.unsupported = true;
            return out;
        }

        // CALL rel32 (E8) / JMP rel32 (E9)
        if (op == 0xE8 || op == 0xE9) {
            out.hasRipRel = true;
            out.isRelBranch = true;
            out.ripDispOffset = static_cast<uint8_t>(cur - p);
            cur += 4;
            out.length = static_cast<uint8_t>(cur - p);
            return out;
        }

        // PUSH imm8 (6A) / PUSH imm32 (68)
        if (op == 0x6A) { cur += 1; out.length = static_cast<uint8_t>(cur - p); return out; }
        if (op == 0x68) { cur += (operand66 ? 2 : 4); out.length = static_cast<uint8_t>(cur - p); return out; }

        // MOV reg, imm8 (B0..B7) / MOV reg, imm32/64 (B8..BF)
        if (op >= 0xB0 && op <= 0xB7) { cur += 1; out.length = static_cast<uint8_t>(cur - p); return out; }
        if (op >= 0xB8 && op <= 0xBF) {
            cur += rexW ? 8 : (operand66 ? 2 : 4);
            out.length = static_cast<uint8_t>(cur - p);
            return out;
        }

        // ALU r/m, r & r, r/m (00..3B where low nibble in 0..3 or 8..B)
        const uint8_t lo = op & 0x0F;
        if (op < 0x40) {
            if (lo <= 3 || (lo >= 8 && lo <= 0xB)) {
                cur = parseModRm(cur);
                out.length = static_cast<uint8_t>(cur - p);
                return out;
            }
            if (lo == 4 || lo == 0xC) { cur += 1; out.length = static_cast<uint8_t>(cur - p); return out; }
            if (lo == 5 || lo == 0xD) { cur += (operand66 ? 2 : 4); out.length = static_cast<uint8_t>(cur - p); return out; }
        }

        // MOVSXD (63), IMUL (69, 6B)
        if (op == 0x63) { cur = parseModRm(cur); out.length = static_cast<uint8_t>(cur - p); return out; }
        if (op == 0x69) { cur = parseModRm(cur); cur += (operand66 ? 2 : 4); out.length = static_cast<uint8_t>(cur - p); return out; }
        if (op == 0x6B) { cur = parseModRm(cur); cur += 1; out.length = static_cast<uint8_t>(cur - p); return out; }

        // Group 1 (80..83)
        if (op == 0x80 || op == 0x83) { cur = parseModRm(cur); cur += 1; out.length = static_cast<uint8_t>(cur - p); return out; }
        if (op == 0x81) { cur = parseModRm(cur); cur += (operand66 ? 2 : 4); out.length = static_cast<uint8_t>(cur - p); return out; }

        // TEST, XCHG, MOV, LEA (84..8D, 8F)
        if ((op >= 0x84 && op <= 0x8D) || op == 0x8F) {
            cur = parseModRm(cur);
            out.length = static_cast<uint8_t>(cur - p);
            return out;
        }

        // TEST al/eax, imm (A8, A9)
        if (op == 0xA8) { cur += 1; out.length = static_cast<uint8_t>(cur - p); return out; }
        if (op == 0xA9) { cur += (operand66 ? 2 : 4); out.length = static_cast<uint8_t>(cur - p); return out; }

        // Shift imm8 (C0, C1), MOV r/m, imm (C6, C7)
        if (op == 0xC0 || op == 0xC1 || op == 0xC6) { cur = parseModRm(cur); cur += 1; out.length = static_cast<uint8_t>(cur - p); return out; }
        if (op == 0xC7) { cur = parseModRm(cur); cur += (operand66 ? 2 : 4); out.length = static_cast<uint8_t>(cur - p); return out; }

        // Shift by 1 / CL (D0..D3)
        if (op >= 0xD0 && op <= 0xD3) { cur = parseModRm(cur); out.length = static_cast<uint8_t>(cur - p); return out; }

        // Group 3 (F6, F7)
        if (op == 0xF6 || op == 0xF7) {
            const uint8_t reg = (*cur >> 3) & 7;
            cur = parseModRm(cur);
            if (reg == 0 || reg == 1) {
                cur += (op == 0xF6) ? 1 : (operand66 ? 2 : 4);
            }
            out.length = static_cast<uint8_t>(cur - p);
            return out;
        }

        // Group 4/5 (FE, FF) — includes JMP/CALL/PUSH/INC/DEC r/m
        if (op == 0xFE || op == 0xFF) {
            cur = parseModRm(cur);
            out.length = static_cast<uint8_t>(cur - p);
            return out;
        }

        out.unsupported = true;
        return out;
    }

    static uint8_t* AllocNearMemory(void* targetAddr, size_t size) {
        SYSTEM_INFO si{};
        GetSystemInfo(&si);
        const uintptr_t gran = si.dwAllocationGranularity;
        const uintptr_t base = reinterpret_cast<uintptr_t>(targetAddr);
        const uintptr_t maxDelta = 0x70000000ULL;

        // Search upward and downward within +-1.75GB of targetAddr
        for (int dir = 0; dir < 2; ++dir) {
            uintptr_t cur = (dir == 0)
                ? ((base + gran) & ~(gran - 1))
                : ((base - gran) & ~(gran - 1));
            for (int step = 0; step < 4096; ++step) {
                if (dir == 0 && (cur < base || cur - base > maxDelta)) break;
                if (dir == 1 && (cur > base || base - cur > maxDelta)) break;

                MEMORY_BASIC_INFORMATION mbi{};
                if (VirtualQuery(reinterpret_cast<void*>(cur), &mbi, sizeof(mbi)) == 0) break;
                if (mbi.State == MEM_FREE && mbi.RegionSize >= size) {
                    uintptr_t cand = (reinterpret_cast<uintptr_t>(mbi.BaseAddress) + gran - 1) & ~(gran - 1);
                    if (cand + size <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize) {
                        void* mem = VirtualAlloc(reinterpret_cast<void*>(cand), size,
                                                 MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
                        if (mem) return static_cast<uint8_t*>(mem);
                    }
                }
                if (dir == 0) {
                    cur = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
                    cur = (cur + gran - 1) & ~(gran - 1);
                } else {
                    const uintptr_t regBase = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
                    if (regBase < gran) break;
                    cur = regBase - gran;
                }
            }
        }
        return nullptr;
    }

    bool Install(void* target, void* detour, void** outOriginal) {
        if (installed_ || !target || !detour || !outOriginal) return false;

        uint8_t* tgt = static_cast<uint8_t*>(target);

        // Decode whole instructions covering at least 5 bytes.
        size_t stolen = 0;
        std::vector<DecodedInsn> insns;
        while (stolen < 5) {
            DecodedInsn d = DecodeX64Insn(tgt + stolen);
            if (d.unsupported || d.length == 0 || stolen + d.length > 32) {
                return false;
            }
            insns.push_back(d);
            stolen += d.length;
        }

        // Allocate a small near-memory block:
        // [0..13]  relay stub: FF 25 00 00 00 00 <detour_64>
        // [16..]   trampoline: stolen instructions (relocated) + FF 25 00 00 00 00 <target+stolen_64>
        uint8_t* block = AllocNearMemory(target, 64);
        if (!block) return false;

        // Check 5-byte relative jump reachability from target to relay stub.
        const intptr_t relayDelta = reinterpret_cast<intptr_t>(block) - reinterpret_cast<intptr_t>(tgt + 5);
        if (relayDelta < INT32_MIN || relayDelta > INT32_MAX) {
            VirtualFree(block, 0, MEM_RELEASE);
            return false;
        }

        // Build relay stub at block[0..13]
        block[0] = 0xFF;
        block[1] = 0x25;
        uint32_t zero = 0;
        std::memcpy(block + 2, &zero, 4);
        uint64_t detourAddr = reinterpret_cast<uint64_t>(detour);
        std::memcpy(block + 6, &detourAddr, 8);

        // Build trampoline at block[16..]
        uint8_t* tramp = block + 16;
        std::memcpy(tramp, tgt, stolen);

        // Relocate any RIP-relative instructions inside the stolen prologue
        size_t off = 0;
        for (const auto& insn : insns) {
            if (insn.hasRipRel) {
                int32_t origDisp = 0;
                std::memcpy(&origDisp, tgt + off + insn.ripDispOffset, 4);
                const intptr_t origNextIp = reinterpret_cast<intptr_t>(tgt + off + insn.length);
                const intptr_t absTarget = origNextIp + origDisp;
                const intptr_t newNextIp = reinterpret_cast<intptr_t>(tramp + off + insn.length);
                const intptr_t newDisp = absTarget - newNextIp;
                if (newDisp < INT32_MIN || newDisp > INT32_MAX) {
                    VirtualFree(block, 0, MEM_RELEASE);
                    return false;
                }
                const int32_t disp32 = static_cast<int32_t>(newDisp);
                std::memcpy(tramp + off + insn.ripDispOffset, &disp32, 4);
            }
            off += insn.length;
        }

        // Append absolute jump back to target + stolen
        tramp[stolen + 0] = 0xFF;
        tramp[stolen + 1] = 0x25;
        std::memcpy(tramp + stolen + 2, &zero, 4);
        uint64_t resumeAddr = reinterpret_cast<uint64_t>(tgt + stolen);
        std::memcpy(tramp + stolen + 6, &resumeAddr, 8);

        FlushInstructionCache(GetCurrentProcess(), block, 64);

        // Save original bytes
        std::memcpy(origBytes_, tgt, stolen);
        stolenLen_ = stolen;
        target_ = tgt;
        trampBlock_ = block;
        *outOriginal = tramp;

        // Patch target atomically with other threads suspended
        std::vector<HANDLE> paused = SuspendOtherThreads(tgt, stolen);
        DWORD oldProt = 0;
        if (VirtualProtect(tgt, stolen, PAGE_EXECUTE_READWRITE, &oldProt)) {
            tgt[0] = 0xE9;
            const int32_t rel32 = static_cast<int32_t>(relayDelta);
            std::memcpy(tgt + 1, &rel32, 4);
            for (size_t i = 5; i < stolen; ++i) tgt[i] = 0x90; // NOP pad
            FlushInstructionCache(GetCurrentProcess(), tgt, stolen);
            VirtualProtect(tgt, stolen, oldProt, &oldProt);
            installed_ = true;
        }
        ResumeThreads(paused);

        if (!installed_) {
            VirtualFree(block, 0, MEM_RELEASE);
            trampBlock_ = nullptr;
            target_ = nullptr;
            *outOriginal = nullptr;
            return false;
        }
        return true;
    }

    void Uninstall() {
        if (!installed_ || !target_) return;
        std::vector<HANDLE> paused = SuspendOtherThreads(target_, stolenLen_);
        DWORD oldProt = 0;
        if (VirtualProtect(target_, stolenLen_, PAGE_EXECUTE_READWRITE, &oldProt)) {
            std::memcpy(target_, origBytes_, stolenLen_);
            FlushInstructionCache(GetCurrentProcess(), target_, stolenLen_);
            VirtualProtect(target_, stolenLen_, oldProt, &oldProt);
        }
        ResumeThreads(paused);
        installed_ = false;
    }

    void FreeTrampoline() {
        if (trampBlock_) {
            VirtualFree(trampBlock_, 0, MEM_RELEASE);
            trampBlock_ = nullptr;
        }
        target_ = nullptr;
        stolenLen_ = 0;
    }

    bool IsInstalled() const { return installed_; }

private:
    static std::vector<HANDLE> SuspendOtherThreads(uint8_t* patchAddr, size_t patchLen) {
        std::vector<HANDLE> handles;
        const DWORD myPid = GetCurrentProcessId();
        const DWORD myTid = GetCurrentThreadId();
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap == INVALID_HANDLE_VALUE) return handles;

        THREADENTRY32 te{};
        te.dwSize = sizeof(te);
        if (Thread32First(snap, &te)) {
            do {
                if (te.th32OwnerProcessID == myPid && te.th32ThreadID != myTid) {
                    HANDLE hThread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, te.th32ThreadID);
                    if (hThread) {
                        if (SuspendThread(hThread) != static_cast<DWORD>(-1)) {
                            // If thread RIP is inside the patch range, briefly resume & retry once.
                            CONTEXT ctx{};
                            ctx.ContextFlags = CONTEXT_CONTROL;
                            if (GetThreadContext(hThread, &ctx)) {
                                const uintptr_t rip = static_cast<uintptr_t>(ctx.Rip);
                                const uintptr_t p0 = reinterpret_cast<uintptr_t>(patchAddr);
                                if (rip >= p0 && rip < p0 + patchLen) {
                                    ResumeThread(hThread);
                                    Sleep(1);
                                    SuspendThread(hThread);
                                }
                            }
                            handles.push_back(hThread);
                        } else {
                            CloseHandle(hThread);
                        }
                    }
                }
            } while (Thread32Next(snap, &te));
        }
        CloseHandle(snap);
        return handles;
    }

    static void ResumeThreads(std::vector<HANDLE>& handles) {
        for (HANDLE h : handles) {
            ResumeThread(h);
            CloseHandle(h);
        }
        handles.clear();
    }

    uint8_t* target_ = nullptr;
    uint8_t* trampBlock_ = nullptr;
    uint8_t origBytes_[32]{};
    size_t stolenLen_ = 0;
    bool installed_ = false;
};

} // namespace nsm::dwm
