/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#include "common/cpu/recompiler/llvm/ir.h"
#include "common/utilities/common.h"
#include "common/cpu/aarch64/a64_decoder.h"
#include "common/cpu/aarch64/cpu.h"
#include "common/utilities/bits.h"
#include "common/utilities/codegen_rev.h"
#include "common/utilities/endian.h"
#include <llvm/Config/llvm-config.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Recorded branch counts, not guesses. Guest PC + instruction word is the
   identity: a recompiled or patched instruction must not inherit stale odds. */
typedef struct {
    SnxU64 pc;
    SnxU32 word;
    SnxU32 taken, fall;
} BranchCount;

typedef struct {
    size_t count;
    SnxU64 digest;
    BranchCount sites[];
} BranchProfile;

static struct {
    _Atomic(BranchProfile*) published;
    atomic_flag initializing;
    _Atomic int ready;
    char identity[96];
    char path[1024]; /* snx_ir_branch_profile's, "" for none */
} g_profile = {.initializing = ATOMIC_FLAG_INIT};

void snx_ir_branch_profile(const char* path) {
    free(atomic_exchange_explicit(&g_profile.published, NULL, memory_order_relaxed));
    atomic_store_explicit(&g_profile.ready, 0, memory_order_relaxed);
    atomic_flag_clear_explicit(&g_profile.initializing, memory_order_release);
    if (path && strlen(path) >= sizeof g_profile.path) {
        snx_error("ir: ir_branch_profile=%s is longer than %u bytes: no branch weights", path,
                  (unsigned)sizeof g_profile.path - 1);
        path = NULL;
    }
    g_profile.identity[0] = 0;
    snprintf(g_profile.path, sizeof g_profile.path, "%s", path ? path : "");
}

SnxU64 snx_ir_profile_module(SnxU64 key, const char* name, const unsigned char id[32], SnxU64 base) {
    static const unsigned char missing_id[32];
    if (!key || !name || !memcmp(id, missing_id, sizeof missing_id)) return 0;
    unsigned char address[8];
    snx_st_le64(address, base);
    key = snx_fnv1a(key, name, strlen(name) + 1);
    key = snx_fnv1a(key, id, 32);
    return snx_fnv1a(key, address, sizeof address);
}

void snx_ir_profile_identity(char identity[96], SnxU64 modules) {
    snprintf(identity, 96, "%016llx-%d-%d-%u-%016llx-%s", (unsigned long long)modules, SNX_ABI,
             SNX_IR_OBJECT_VERSION, (unsigned)CODEGEN_REV, (unsigned long long)snx_a64_decoder_hash(),
             LLVM_VERSION_STRING);
}

void snx_ir_profile_select(const char* override, const char* directory, SnxU64 modules) {
    if (override && *override) {
        snx_ir_branch_profile(strcmp(override, "off") ? override : NULL);
        return;
    }
    if (directory && modules) {
        char identity[96], relative[128];
        snx_ir_profile_identity(identity, modules);
        snprintf(relative, sizeof relative, "branch-profiles/%s.txt", identity);
        char* path = snx_path_join(directory, relative);
        if (path && snx_is_file(path)) {
            snx_ir_branch_profile(path);
            if (g_profile.path[0]) strcpy(g_profile.identity, identity);
            free(path);
            return;
        }
        free(path);
    }
    snx_ir_branch_profile(NULL);
}

static int by_site(const void* a, const void* b) {
    const BranchCount* x = a;
    const BranchCount* y = b;
    if (x->pc != y->pc) return x->pc < y->pc ? -1 : 1;
    return (x->word > y->word) - (x->word < y->word);
}

/* The file ir_branch_profile names, said when it cannot be read and for each kind of line that gives no weights */
static BranchProfile* read_profile(void) {
    const char* path = g_profile.path;
    FILE* file;
    size_t count = 0, capacity = 64, number = 0, bad = 0, bad_at = 0;
    char bad_line[96] = {0};
    if (!*path) return NULL;
    if (!(file = snx_fopen(path, "rb"))) {
        snx_error("ir: ir_branch_profile=%s cannot be read (%s): no branch weights", path, strerror(errno));
        return NULL;
    }
    if (g_profile.identity[0]) {
        char header[128], expected[128];
        snprintf(expected, sizeof expected, "# snx-branch-profile-v1 %s\n", g_profile.identity);
        if (!fgets(header, sizeof header, file) || strcmp(header, expected)) {
            fclose(file);
            snx_error("ir: %s has a stale or missing branch profile manifest", path);
            return NULL;
        }
    }
    BranchProfile* profile = malloc(sizeof(*profile) + capacity * sizeof(BranchCount));
    if (!profile) {
        fclose(file);
        snx_error("ir: ir_branch_profile=%s: no memory to read it: no branch weights", path);
        return NULL;
    }
    SnxU64 digest = SNX_FNV_BASIS;
    char line[160];
    while (fgets(line, sizeof(line), file)) {
        unsigned long long pc, taken, fall;
        unsigned word;
        ++number;
        digest = snx_fnv1a(digest, line, strlen(line));
        if (line[0] == '#' || line[0] == '\n') continue;
        if (sscanf(line, "%llx %x %llu %llu", &pc, &word, &taken, &fall) != 4) {
            if (!bad++) {
                bad_at = number;
                snprintf(bad_line, sizeof bad_line, "%.*s", (int)strcspn(line, "\r\n"), line);
            }
            continue;
        }
        if (!taken && !fall) continue;
        if (count == capacity) {
            BranchProfile* larger =
                capacity < (1u << 20) ? realloc(profile, sizeof(*profile) + capacity * 2 * sizeof(BranchCount)) : NULL;
            if (!larger) {
                snx_error("ir: ir_branch_profile=%s: %s %zu branches: line %zu and those after it give no weights",
                          path, capacity < (1u << 20) ? "no memory for more than" : "it reads at most", count, number);
                if (g_profile.identity[0]) {
                    free(profile);
                    fclose(file);
                    return NULL;
                }
                break;
            }
            capacity *= 2;
            profile = larger;
        }
        /* Normalize counts before converting to LLVM's 32-bit metadata. */
        while (taken > 0xFFFFFFFFULL || fall > 0xFFFFFFFFULL) {
            taken = taken / 2 + taken % 2;
            fall = fall / 2 + fall % 2;
        }
        profile->sites[count++] = (BranchCount){pc, word, (SnxU32)taken, (SnxU32)fall};
    }
    int failed = ferror(file);
    fclose(file);
    if (failed || (g_profile.identity[0] && bad)) {
        free(profile);
        snx_error("ir: %s could not be read as a complete branch profile", path);
        return NULL;
    }
    if (bad)
        snx_error("ir: ir_branch_profile=%s: %zu line%s not a branch's address and word in hex, then how many times it "
                  "was taken and not taken (line %zu: \"%s\"): no weights from %s",
                  path, bad, bad > 1 ? "s are" : " is", bad_at, bad_line, bad > 1 ? "them" : "it");
    qsort(profile->sites, count, sizeof(BranchCount), by_site);
    /* Keep one representative per identity. qsort does not preserve the input order of equal identities,
       so this does not promise which repeated entry supplies its counts. */
    size_t out = 0;
    for (size_t i = 0; i < count; ++i) {
        if ((i && by_site(&profile->sites[i], &profile->sites[i - 1]) == 0)) continue;
        profile->sites[out++] = profile->sites[i];
    }
    profile->count = out;
    profile->digest = out ? digest : 0;
    return profile;
}

static const BranchProfile* branch_profile(void) {
    if (!atomic_load_explicit(&g_profile.ready, memory_order_acquire)) {
        if (!atomic_flag_test_and_set_explicit(&g_profile.initializing, memory_order_acquire)) {
            BranchProfile* data = read_profile();
            atomic_store_explicit(&g_profile.published, data, memory_order_release);
            atomic_store_explicit(&g_profile.ready, 1, memory_order_release);
        } else {
            while (!atomic_load_explicit(&g_profile.ready, memory_order_acquire)) {}
        }
    }
    return atomic_load_explicit(&g_profile.published, memory_order_acquire);
}

SnxU64 snx_ir_profile_digest(void) {
    const BranchProfile* profile = branch_profile();
    return profile ? profile->digest : 0;
}

/* A named local ELF object keeps the two counters discoverable without a new runtime ABI or an imported helper.
   Different code units can contain the same guest branch. The collector sums those local objects by PC and word.
   The atomic add counts concurrent guest threads too. Only a profiling build emits it. */
static void count_branch(SnxIr* ir, LLVMValueRef branch, SnxU64 pc, SnxU32 word) {
    char name[80];
    snprintf(name, sizeof name, "snx_bp_v1_%llx_%08x", (unsigned long long)pc, (unsigned)word);
    LLVMTypeRef type = LLVMArrayType(ir->t_i64, 2);
    LLVMValueRef counts = LLVMGetNamedGlobal(ir->mod, name);
    if (!counts) {
        counts = LLVMAddGlobal(ir->mod, type, name);
        LLVMSetLinkage(counts, LLVMInternalLinkage);
        LLVMSetInitializer(counts, LLVMConstNull(type));
        LLVMSetAlignment(counts, 8);
    }
    LLVMValueRef zero = ir_i32(ir, 0), one = ir_i32(ir, 1);
    LLVMValueRef yes_index[] = {zero, zero}, no_index[] = {zero, one};
    LLVMValueRef yes = LLVMConstInBoundsGEP2(type, counts, yes_index, 2);
    LLVMValueRef no = LLVMConstInBoundsGEP2(type, counts, no_index, 2);
    LLVMPositionBuilderBefore(ir->b, branch);
    LLVMValueRef counter = LLVMBuildSelect(ir->b, LLVMGetCondition(branch), yes, no, "");
    LLVMValueRef add = LLVMBuildAtomicRMW(ir->b, LLVMAtomicRMWBinOpAdd, counter, ir_i64(ir, 1),
                                         LLVMAtomicOrderingMonotonic, 0);
    LLVMSetAlignment(add, 8);
    LLVMPositionBuilderAtEnd(ir->b, LLVMGetInstructionParent(branch));
}

void ir_profile_branch(SnxIr* ir, LLVMValueRef branch, SnxU64 pc, SnxU32 word) {
    if (ir->count_branches) count_branch(ir, branch, pc, word);
    const BranchProfile* profile = branch_profile();
    if (!profile) return;
    size_t lo = 0, hi = profile->count;
    BranchCount key = {.pc = pc, .word = word};
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (by_site(&profile->sites[mid], &key) < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo == profile->count || by_site(&profile->sites[lo], &key)) return;
    const BranchCount* sample = &profile->sites[lo];
    LLVMMetadataRef weights[] = {LLVMMDStringInContext2(ir->ctx, "branch_weights", 14),
                                 LLVMValueAsMetadata(ir_i32(ir, sample->taken ? sample->taken : 1)),
                                 LLVMValueAsMetadata(ir_i32(ir, sample->fall ? sample->fall : 1))};
    LLVMSetMetadata(branch, LLVMGetMDKindIDInContext(ir->ctx, "prof", 4),
                    LLVMMetadataAsValue(ir->ctx, LLVMMDNodeInContext2(ir->ctx, weights, 3)));
}
