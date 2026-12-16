// port/clang/xg2_ptr32.cpp: a clang plugin for the Linux and macOS builds (built and loaded by port/CMakeLists.txt).
//
// The game keeps its pointers in 4 bytes (P32: __ptr32 __uptr, docs/PORT_64BIT.md), which clang compiles as pointers in
// LLVM address space 271 (270: sign-extended __sptr).
//
// On x86-64 (Linux), everything the game points at sits below 4 GB. Clang's x86 code generator handles loads, stores
// and plain conversions of such pointers, and Ptr32Pass (last in the optimiser) rewrites what the optimiser makes of
// them that the backend doesn't lower directly:
//   - a copy or fill through one (memcpy / memmove / memset in address space 270/271)
//   - a conversion between the two pointer sizes inside a constant table (addrspacecast in a static initialiser)
//   - the same conversion on a vector of pointers (combined stores)
//   - a call straight through a 4-byte function pointer (port code without PC_FN)
//
// On AArch64 (macOS), the low 4 GB is __PAGEZERO and the executable is slid above 4 GB by ASLR, so 4-byte pointers in
// [0x80000000, 0xFFFFFFFF] are kept as offsets from g_xg2_ptr_base (imgBase - 0x90000000, port/src/lowmem.cpp; values
// below 0x80000000 such as NULL, small integer OSMesg values and PC_LNUM numbers stay as they are):
//   - AArch64CastCapturePass (first in the optimiser, before InstCombine) holds direct C casts between 64-bit pointers
//     and 32-bit integers in game code as @__xg2_ptr_to_i32 / @__xg2_i32_to_ptr calls so tests like `(s32)p < 0` check
//     the encoded 32-bit address rather than bit 31 of the host pointer, and lowers float-to-unsigned conversions
//     (`fptoui` <= 32 bits) through signed 64-bit truncation as N64 `trunc.w.s` and x86 `cvttss2si` behave on negative
//     floats (AArch64 `fcvtzu` saturates to 0).
//   - Ptr32Pass (last in the optimiser) widens P32 parameters to 64-bit registers across call boundaries, expands the
//     held cast calls and address-space-270/271 loads, stores, atomics and conversions against g_xg2_ptr_base, and
//     fills static tables of 4-byte pointers in a start-up constructor (@xg2_ptr32_global_init, after xg2_init_ptr_base).
//
// ArrayAlignPass (declared arrays aligned only to their element type, undoing the ABI's 16-byte large-array rule) and
// OwnWideningPass (each function widens its own s8/u8/s16/u16 parameters, as on the N64 and Windows) run first in the
// optimiser on both x86-64 and AArch64.
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Module.h"
#include "llvm/Passes/PassBuilder.h"
#if __has_include("llvm/Plugins/PassPlugin.h")
#include "llvm/Plugins/PassPlugin.h"
#else
#include "llvm/Passes/PassPlugin.h"
#endif
#include "llvm/Support/ModRef.h"
#include "llvm/TargetParser/Triple.h"
#include "llvm/Transforms/Utils/ModuleUtils.h"

using namespace llvm;

namespace {

constexpr StringLiteral kPtrToI32Helper = "__xg2_ptr_to_i32";
constexpr StringLiteral kI32ToPtrHelper = "__xg2_i32_to_ptr";

// 32-bit pointer address spaces: 270 sign-extends (__sptr), 271 zero-extends (__uptr)
bool Is32(unsigned as) {
    return as == 270 || as == 271;
}
bool Is32(Type* t) {
    t = t->getScalarType();
    return t->isPointerTy() && Is32(t->getPointerAddressSpace());
}
bool IsPtr0(Type* t) {
    t = t->getScalarType();
    return t->isPointerTy() && t->getPointerAddressSpace() == 0;
}
// a conversion between a 32-bit and a 64-bit (address space 0) pointer
bool IsSizeCast(unsigned from, unsigned to) {
    return (Is32(from) && to == 0) || (from == 0 && Is32(to));
}

// Skip explicit runtime encode/decode helpers (matches both C names and C++ Itanium mangled names)
bool IsPtr32RuntimeHelper(StringRef name) {
    return name.contains("xg2_p32_") || name.contains("xg2_pc_addr_") || name.contains("xg2_va_ptr_") ||
           name.contains("xg2_init_ptr_base") || name == kPtrToI32Helper ||
           name == kI32ToPtrHelper || name == "xg2_ptr32_global_init";
}

bool IsN64FuncName(StringRef name) {
    if (!name.empty() && name[0] == '\1') name = name.drop_front(1);
    if (!name.empty() && name[0] == '_') name = name.drop_front(1);
    return name.starts_with("func_") && name.size() >= 13;
}

bool IsInXg2GameSection(const Function& f) {
    return f.hasSection() && f.getSection().contains("xg2");
}

Type* IntOf(IRBuilder<>& b, Type* like, unsigned bits) {
    Type* i = b.getIntNTy(bits);
    if (auto* vt = dyn_cast<VectorType>(like)) return VectorType::get(i, vt->getElementCount());
    return i;
}

Type* Ptr0Of(IRBuilder<>& b, Type* like) {
    Type* p = b.getPtrTy(0);
    if (auto* vt = dyn_cast<VectorType>(like)) return VectorType::get(p, vt->getElementCount());
    return p;
}

Value* SplatIfVec(IRBuilder<>& b, Value* scalar, Type* like) {
    if (auto* vt = dyn_cast<VectorType>(like)) return b.CreateVectorSplat(vt->getElementCount(), scalar);
    return scalar;
}

Value* LoadPtrBase(IRBuilder<>& b, Module& m) {
    Type* i64 = b.getInt64Ty();
    Constant* gv = m.getOrInsertGlobal("g_xg2_ptr_base", i64);
    auto* ld = b.CreateLoad(i64, gv, "xg2.ptr.base");
    ld->setAlignment(Align(8));
    return ld;
}

bool IsLoadOfPtrBase(const Value* v) {
    auto* ld = dyn_cast<LoadInst>(v);
    if (!ld) return false;
    const Value* ptr = ld->getPointerOperand()->stripPointerCasts();
    return ptr->getName() == "g_xg2_ptr_base";
}

bool IsTruncOfPtrBase(const Value* v) {
    auto* tr = dyn_cast<TruncInst>(v);
    return tr && tr->getDestTy()->getScalarSizeInBits() == 32 && IsLoadOfPtrBase(tr->getOperand(0));
}

Function* GetOrCreatePtrToI32Decl(Module& m) {
    LLVMContext& ctx = m.getContext();
    FunctionType* ft = FunctionType::get(Type::getInt32Ty(ctx), {PointerType::get(ctx, 0)}, false);
    FunctionCallee fc = m.getOrInsertFunction(kPtrToI32Helper, ft);
    auto* fn = cast<Function>(fc.getCallee());
    fn->setDoesNotThrow();
    fn->setWillReturn();
    fn->setDoesNotFreeMemory();
    fn->setNoSync();
    fn->setMemoryEffects(MemoryEffects::none());
    return fn;
}

Function* GetOrCreateI32ToPtrDecl(Module& m) {
    LLVMContext& ctx = m.getContext();
    FunctionType* ft = FunctionType::get(PointerType::get(ctx, 0), {Type::getInt32Ty(ctx)}, false);
    FunctionCallee fc = m.getOrInsertFunction(kI32ToPtrHelper, ft);
    auto* fn = cast<Function>(fc.getCallee());
    fn->setDoesNotThrow();
    fn->setWillReturn();
    fn->setDoesNotFreeMemory();
    fn->setNoSync();
    fn->setMemoryEffects(MemoryEffects::none());
    return fn;
}

// AArch64: encode a 64-bit integer address (scalar i64 or <N x i64>) into 32-bit (i32 or <N x i32>)
Value* EncodeU64ToI32(IRBuilder<>& b, Module& m, Value* u64, Type* i32Ty) {
    Type* i64Ty = u64->getType();
    Value* base = SplatIfVec(b, LoadPtrBase(b, m), i64Ty);
    Constant* k80 = ConstantInt::get(i64Ty, 0x80000000ULL);
    Value* lo = b.CreateAdd(base, k80);
    Value* off = b.CreateSub(u64, lo);
    Value* inArena = b.CreateICmpULT(off, k80);
    Value* rel = b.CreateSub(u64, base);
    Value* chosen = b.CreateSelect(inArena, rel, u64);
    return b.CreateTrunc(chosen, i32Ty);
}

Value* EncodePtr64ToI32(IRBuilder<>& b, Module& m, Value* ptr64, Type* i32Ty) {
    Value* u64 = b.CreatePtrToInt(ptr64, IntOf(b, ptr64->getType(), 64));
    return EncodeU64ToI32(b, m, u64, i32Ty);
}

// AArch64: decode a 32-bit encoded integer (scalar i32 or <N x i32>) into 64-bit (i64 or <N x i64>)
Value* DecodeI32ToU64(IRBuilder<>& b, Module& m, Value* w32, Type* i64Ty) {
    Type* i32Ty = w32->getType();
    Constant* k80 = ConstantInt::get(i32Ty, 0x80000000ULL);
    Value* hi = b.CreateICmpUGE(w32, k80);
    Value* u64 = b.CreateZExt(w32, i64Ty);
    Value* base = SplatIfVec(b, LoadPtrBase(b, m), i64Ty);
    Value* relocated = b.CreateAdd(base, u64);
    return b.CreateSelect(hi, relocated, u64);
}

Value* DecodeI32ToPtr64(IRBuilder<>& b, Module& m, Value* w32, Type* ptr64Ty) {
    Value* u64 = DecodeI32ToU64(b, m, w32, IntOf(b, ptr64Ty, 64));
    return b.CreateIntToPtr(u64, ptr64Ty);
}

// the conversion as integers:
// - x86-64: 64 -> 32 truncates; 32 -> 64 extends with zeros (271) or the sign (270)
// - AArch64: range-guarded ASLR-relative encoding/decoding via g_xg2_ptr_base
Value* CastAsInts(IRBuilder<>& b, Module& m, Value* v, Type* to, bool isAArch64) {
    Type* from = v->getType();
    const unsigned fromAs = from->getScalarType()->getPointerAddressSpace();
    const unsigned fromBits = Is32(fromAs) ? 32 : 64, toBits = fromBits == 32 ? 64 : 32;
    if (!isAArch64) {
        Value* n = b.CreatePtrToInt(v, IntOf(b, from, fromBits));
        n = toBits < fromBits ? b.CreateTrunc(n, IntOf(b, to, toBits))
            : fromAs == 270   ? b.CreateSExt(n, IntOf(b, to, toBits))
                              : b.CreateZExt(n, IntOf(b, to, toBits));
        return b.CreateIntToPtr(n, to);
    }
    if (fromBits == 32) {
        Value* w32 = b.CreatePtrToInt(v, IntOf(b, from, 32));
        return DecodeI32ToPtr64(b, m, w32, to);
    }
    Value* w32 = EncodePtr64ToI32(b, m, v, IntOf(b, to, 32));
    return b.CreateIntToPtr(w32, to);
}

// x86-64 constant folding: ptrtoint, trunc and inttoptr are constant expressions the x86-64 code generator can emit
// as a 4-byte relocation when linked below 4 GB
Constant* FixConstantX86(Constant* c, DenseMap<Constant*, Constant*>& done) {
    if (isa<GlobalValue>(c)) return c;  // (its operands are its initialiser, not part of this constant)
    if (auto it = done.find(c); it != done.end()) return it->second;
    Constant* out = c;
    if (auto* ce = dyn_cast<ConstantExpr>(c)) {
        SmallVector<Constant*, 4> ops;
        bool changed = false;
        for (Value* op : ce->operands()) {
            Constant* f = FixConstantX86(cast<Constant>(op), done);
            changed |= f != op;
            ops.push_back(f);
        }
        if (ce->getOpcode() == Instruction::AddrSpaceCast &&
            IsSizeCast(ce->getOperand(0)->getType()->getScalarType()->getPointerAddressSpace(),
                       ce->getType()->getScalarType()->getPointerAddressSpace()) &&
            !ce->getType()->isVectorTy() && ce->getOperand(0)->getType()->getPointerAddressSpace() == 0) {
            Type* i64 = Type::getInt64Ty(c->getContext());
            Type* i32 = Type::getInt32Ty(c->getContext());
            out = ConstantExpr::getIntToPtr(ConstantExpr::getTrunc(ConstantExpr::getPtrToInt(ops[0], i64), i32),
                                            ce->getType());
        } else if (changed) {
            out = ce->getWithOperands(ops);
        }
    } else if (isa<ConstantAggregate>(c)) {
        SmallVector<Constant*, 8> ops;
        bool changed = false;
        for (Value* op : c->operands()) {
            Constant* f = FixConstantX86(cast<Constant>(op), done);
            changed |= f != op;
            ops.push_back(f);
        }
        if (changed) {
            if (auto* a = dyn_cast<ConstantArray>(c)) out = ConstantArray::get(a->getType(), ops);
            else if (auto* s = dyn_cast<ConstantStruct>(c)) out = ConstantStruct::get(s->getType(), ops);
            else out = ConstantVector::get(ops);
        }
    }
    done[c] = out;
    return out;
}

bool IsConstPtr0ToI32(const ConstantExpr* ce) {
    if (ce->getType()->getScalarSizeInBits() != 32) return false;
    if (ce->getOpcode() == Instruction::PtrToInt && IsPtr0(ce->getOperand(0)->getType())) return true;
    if (ce->getOpcode() == Instruction::Trunc) {
        if (auto* inner = dyn_cast<ConstantExpr>(ce->getOperand(0))) {
            if (inner->getOpcode() == Instruction::PtrToInt && IsPtr0(inner->getOperand(0)->getType())) return true;
        }
    }
    return false;
}

bool IsConstI32ToPtr0(const ConstantExpr* ce) {
    if (ce->getOpcode() != Instruction::IntToPtr || !IsPtr0(ce->getType())) return false;
    Constant* src = ce->getOperand(0);
    if (src->getType()->getScalarSizeInBits() == 32) return true;
    if (auto* inner = dyn_cast<ConstantExpr>(src)) {
        if ((inner->getOpcode() == Instruction::ZExt || inner->getOpcode() == Instruction::SExt) &&
            inner->getOperand(0)->getType()->getScalarSizeInBits() == 32) {
            return true;
        }
    }
    return false;
}

// Extract the i32 source of an IntToPtrInst `i2p` when it stems from a 32-bit integer (directly or via zext/sext)
Value* ExtractI32ForIntToPtr(IntToPtrInst* i2p) {
    if (!IsPtr0(i2p->getType())) return nullptr;
    Value* src = i2p->getOperand(0);
    if (src->getType()->getScalarSizeInBits() == 32) return src;
    if (src->getType()->getScalarSizeInBits() == 64) {
        if (auto* ze = dyn_cast<ZExtInst>(src); ze && ze->getSrcTy()->getScalarSizeInBits() == 32) {
            return ze->getOperand(0);
        }
        if (auto* se = dyn_cast<SExtInst>(src); se && se->getSrcTy()->getScalarSizeInBits() == 32) {
            return se->getOperand(0);
        }
    }
    return nullptr;
}

bool HasDirectCastConst(Constant* c, DenseMap<Constant*, bool>& seen) {
    if (isa<GlobalValue>(c)) return false;
    if (auto it = seen.find(c); it != seen.end()) return it->second;
    bool r = false;
    if (auto* ce = dyn_cast<ConstantExpr>(c)) {
        if (!ce->getType()->isVectorTy() && (IsConstPtr0ToI32(ce) || IsConstI32ToPtr0(ce))) r = true;
    }
    for (Value* op : c->operands())
        if (!r && isa<Constant>(op)) r = HasDirectCastConst(cast<Constant>(op), seen);
    seen[c] = r;
    return r;
}

Value* CaptureDirectCastConst(IRBuilder<>& b, Module& m, Constant* c, DenseMap<Constant*, bool>& seen) {
    if (!HasDirectCastConst(c, seen)) return c;
    if (auto* ce = dyn_cast<ConstantExpr>(c)) {
        if (!ce->getType()->isVectorTy() && IsConstPtr0ToI32(ce)) {
            Constant* ptrConst = ce->getOpcode() == Instruction::Trunc
                                     ? cast<ConstantExpr>(ce->getOperand(0))->getOperand(0)
                                     : ce->getOperand(0);
            Value* ptrVal = CaptureDirectCastConst(b, m, ptrConst, seen);
            return b.CreateCall(GetOrCreatePtrToI32Decl(m), {ptrVal});
        }
        if (!ce->getType()->isVectorTy() && IsConstI32ToPtr0(ce)) {
            Constant* src = ce->getOperand(0);
            Constant* i32Const = src->getType()->isIntegerTy(32)
                                     ? src
                                     : isa<ConstantInt>(src) ? ConstantExpr::getTrunc(src, b.getInt32Ty())
                                                             : cast<ConstantExpr>(src)->getOperand(0);
            Value* i32Val = CaptureDirectCastConst(b, m, i32Const, seen);
            return b.CreateCall(GetOrCreateI32ToPtrDecl(m), {i32Val});
        }
        Instruction* inst = ce->getAsInstruction();
        for (unsigned j = 0; j < ce->getNumOperands(); j++) {
            inst->setOperand(j, CaptureDirectCastConst(b, m, cast<Constant>(ce->getOperand(j)), seen));
        }
        return b.Insert(inst);
    }
    if (auto* cv = dyn_cast<ConstantVector>(c)) {
        Value* agg = PoisonValue::get(cv->getType());
        for (unsigned idx = 0; idx < cv->getNumOperands(); idx++) {
            Value* elem = CaptureDirectCastConst(b, m, cv->getOperand(idx), seen);
            agg = b.CreateInsertElement(agg, elem, b.getInt32(idx));
        }
        return agg;
    }
    if (isa<ConstantArray>(c) || isa<ConstantStruct>(c)) {
        Value* agg = PoisonValue::get(c->getType());
        for (unsigned idx = 0; idx < c->getNumOperands(); idx++) {
            Value* elem = CaptureDirectCastConst(b, m, cast<Constant>(c->getOperand(idx)), seen);
            agg = b.CreateInsertValue(agg, elem, {idx});
        }
        return agg;
    }
    return c;
}

// Phase 1 (`PipelineStartEP`, AArch64 only): capture direct C casts `(s32)ptr64` and `(T *)(u32_or_s32)` before
// InstCombine can fold `((s32)ptr64 < 0)` into a bit-31 check on the unencoded 64-bit host address.
struct AArch64CastCapturePass : PassInfoMixin<AArch64CastCapturePass> {
    PreservedAnalyses run(Module& m, ModuleAnalysisManager&) {
        if (!Triple(m.getTargetTriple()).isAArch64()) return PreservedAnalyses::all();
        DenseMap<Constant*, bool> seen;
        bool changed = false;

        for (Function& f : m) {
            if (f.isDeclaration() || !IsInXg2GameSection(f) || IsPtr32RuntimeHelper(f.getName())) continue;
            SmallVector<Instruction*, 16> work;
            for (Instruction& i : instructions(f)) work.push_back(&i);
            DenseMap<std::pair<BasicBlock*, Constant*>, Value*> phiCache;

            for (Instruction* i : work) {
                if (auto* phi = dyn_cast<PHINode>(i)) {
                    for (unsigned k = 0; k < phi->getNumIncomingValues(); k++) {
                        auto* c = dyn_cast<Constant>(phi->getIncomingValue(k));
                        if (!c || isa<GlobalValue>(c) || !HasDirectCastConst(c, seen)) continue;
                        BasicBlock* pred = phi->getIncomingBlock(k);
                        auto key = std::make_pair(pred, c);
                        Value* val = nullptr;
                        if (auto it = phiCache.find(key); it != phiCache.end()) {
                            val = it->second;
                        } else {
                            IRBuilder<> pb(pred->getTerminator());
                            val = CaptureDirectCastConst(pb, m, c, seen);
                            phiCache[key] = val;
                        }
                        phi->setIncomingValue(k, val);
                        changed = true;
                    }
                } else {
                    for (unsigned k = 0; k < i->getNumOperands(); k++) {
                        auto* c = dyn_cast<Constant>(i->getOperand(k));
                        if (!c || isa<GlobalValue>(c) || !HasDirectCastConst(c, seen)) continue;
                        IRBuilder<> cb(i);
                        i->setOperand(k, CaptureDirectCastConst(cb, m, c, seen));
                        changed = true;
                    }
                }

                IRBuilder<> b(i);
                if (auto* p2i = dyn_cast<PtrToIntInst>(i)) {
                    if (!p2i->getType()->isVectorTy() && IsPtr0(p2i->getPointerOperand()->getType()) &&
                        p2i->getType()->isIntegerTy(32)) {
                        Value* call = b.CreateCall(GetOrCreatePtrToI32Decl(m), {p2i->getPointerOperand()});
                        call->takeName(p2i);
                        p2i->replaceAllUsesWith(call);
                        p2i->eraseFromParent();
                        changed = true;
                    }
                } else if (auto* tr = dyn_cast<TruncInst>(i)) {
                    if (!tr->getType()->isVectorTy() && tr->getDestTy()->isIntegerTy(32)) {
                        if (auto* p2i64 = dyn_cast<PtrToIntInst>(tr->getOperand(0));
                            p2i64 && IsPtr0(p2i64->getPointerOperand()->getType()) &&
                            p2i64->getType()->isIntegerTy(64)) {
                            Value* call = b.CreateCall(GetOrCreatePtrToI32Decl(m), {p2i64->getPointerOperand()});
                            call->takeName(tr);
                            tr->replaceAllUsesWith(call);
                            tr->eraseFromParent();
                            changed = true;
                        }
                    }
                } else if (auto* i2p = dyn_cast<IntToPtrInst>(i)) {
                    if (!i2p->getType()->isVectorTy() && IsPtr0(i2p->getType())) {
                        Value* src = i2p->getOperand(0);
                        Value* w32 = ExtractI32ForIntToPtr(i2p);
                        if (!w32 && src->getType()->isIntegerTy(64)) {
                            w32 = b.CreateTrunc(src, b.getInt32Ty());
                        } else if (!w32 && src->getType()->isIntegerTy() && src->getType()->getIntegerBitWidth() < 32) {
                            w32 = b.CreateZExt(src, b.getInt32Ty());
                        }
                        if (w32) {
                            Value* call = b.CreateCall(GetOrCreateI32ToPtrDecl(m), {w32});
                            call->takeName(i2p);
                            i2p->replaceAllUsesWith(call);
                            i2p->eraseFromParent();
                            changed = true;
                        }
                    }
                } else if (auto* fp2u = dyn_cast<FPToUIInst>(i)) {
                    // N64 MIPS (`trunc.w.s`) and x86-64 (`cvttss2si`) convert negative floats cast to u8/u16/u32 via
                    // signed truncation modulo 2^N (e.g. `(u16)(-7296.0f) == 0xE380`), whereas AArch64 `fcvtzu`
                    // saturates negative inputs to 0. Lowering `fptoui` (`<= 32` bits) through `fptosi -> i64 -> trunc`
                    // preserves both negative two's-complement wrap and unsigned `[2^31, 2^32)` range on AArch64.
                    const unsigned bits = fp2u->getDestTy()->getScalarSizeInBits();
                    if (bits <= 32) {
                        Value* s64 = b.CreateFPToSI(fp2u->getOperand(0), IntOf(b, fp2u->getType(), 64));
                        Value* tr = b.CreateTrunc(s64, fp2u->getType());
                        tr->takeName(fp2u);
                        fp2u->replaceAllUsesWith(tr);
                        fp2u->eraseFromParent();
                        changed = true;
                    }
                }
            }
        }
        return changed ? PreservedAnalyses::none() : PreservedAnalyses::all();
    }
};

bool HasSizeCast(Constant* c, DenseMap<Constant*, bool>& seen, bool isAArch64, bool allowDirectIntToPtr = true) {
    if (isa<GlobalValue>(c)) return false;
    if (auto it = seen.find(c); it != seen.end()) return it->second;
    bool r = false;
    if (auto* ce = dyn_cast<ConstantExpr>(c)) {
        if (ce->getOpcode() == Instruction::AddrSpaceCast &&
            IsSizeCast(ce->getOperand(0)->getType()->getScalarType()->getPointerAddressSpace(),
                       ce->getType()->getScalarType()->getPointerAddressSpace())) {
            r = true;
        } else if (isAArch64 && (IsConstPtr0ToI32(ce) || (allowDirectIntToPtr && IsConstI32ToPtr0(ce)))) {
            r = true;
        }
    }
    for (Value* op : c->operands())
        if (!r && isa<Constant>(op)) r = HasSizeCast(cast<Constant>(op), seen, isAArch64, allowDirectIntToPtr);
    seen[c] = r;
    return r;
}

// AArch64: materialize a constant expression or aggregate containing 32<->64 pointer conversions at runtime
Value* MaterializeConstantAArch64(IRBuilder<>& b, Module& m, Constant* c, DenseMap<Constant*, bool>& seen,
                                  bool allowDirectIntToPtr = true) {
    if (!HasSizeCast(c, seen, true, allowDirectIntToPtr)) return c;
    if (auto* ce = dyn_cast<ConstantExpr>(c)) {
        if (ce->getOpcode() == Instruction::AddrSpaceCast &&
            IsSizeCast(ce->getOperand(0)->getType()->getScalarType()->getPointerAddressSpace(),
                       ce->getType()->getScalarType()->getPointerAddressSpace())) {
            Value* op0 = MaterializeConstantAArch64(b, m, ce->getOperand(0), seen, allowDirectIntToPtr);
            return CastAsInts(b, m, op0, ce->getType(), true);
        }
        if (ce->getOpcode() == Instruction::PtrToInt && IsPtr0(ce->getOperand(0)->getType()) &&
            ce->getType()->getScalarSizeInBits() == 32) {
            Value* op0 = MaterializeConstantAArch64(b, m, ce->getOperand(0), seen, allowDirectIntToPtr);
            return EncodePtr64ToI32(b, m, op0, ce->getType());
        }
        if (ce->getOpcode() == Instruction::Trunc && ce->getType()->getScalarSizeInBits() == 32) {
            if (auto* inner = dyn_cast<ConstantExpr>(ce->getOperand(0));
                inner && inner->getOpcode() == Instruction::PtrToInt && IsPtr0(inner->getOperand(0)->getType())) {
                Value* op0 = MaterializeConstantAArch64(b, m, inner->getOperand(0), seen, allowDirectIntToPtr);
                return EncodePtr64ToI32(b, m, op0, ce->getType());
            }
        }
        if (allowDirectIntToPtr && IsConstI32ToPtr0(ce)) {
            Constant* src = ce->getOperand(0);
            Constant* i32Const = src->getType()->getScalarSizeInBits() == 32
                                     ? src
                                     : cast<ConstantExpr>(src)->getOperand(0);
            Value* w32 = MaterializeConstantAArch64(b, m, i32Const, seen, allowDirectIntToPtr);
            return DecodeI32ToPtr64(b, m, w32, ce->getType());
        }
        Instruction* inst = ce->getAsInstruction();
        for (unsigned j = 0; j < ce->getNumOperands(); j++) {
            inst->setOperand(
                j, MaterializeConstantAArch64(b, m, cast<Constant>(ce->getOperand(j)), seen, allowDirectIntToPtr));
        }
        return b.Insert(inst);
    }
    if (auto* cv = dyn_cast<ConstantVector>(c)) {
        Value* agg = PoisonValue::get(cv->getType());
        for (unsigned idx = 0; idx < cv->getNumOperands(); idx++) {
            Value* elem = MaterializeConstantAArch64(b, m, cv->getOperand(idx), seen, allowDirectIntToPtr);
            agg = b.CreateInsertElement(agg, elem, b.getInt32(idx));
        }
        return agg;
    }
    if (isa<ConstantArray>(c) || isa<ConstantStruct>(c)) {
        Value* agg = PoisonValue::get(c->getType());
        for (unsigned idx = 0; idx < c->getNumOperands(); idx++) {
            Value* elem = MaterializeConstantAArch64(b, m, cast<Constant>(c->getOperand(idx)), seen, allowDirectIntToPtr);
            agg = b.CreateInsertValue(agg, elem, {idx});
        }
        return agg;
    }
    return c;
}

// AArch64: replace 4-byte encoded pointer leaves inside a global static initializer with null/zero and emit runtime
// stores into the module's priority-200 constructor
Constant* SplitGlobalInitAArch64(GlobalVariable& g, Constant* c, SmallVectorImpl<Value*>& path, IRBuilder<>& ctorB,
                                 Module& m, DenseMap<Constant*, bool>& seen) {
    if (!HasSizeCast(c, seen, true, false)) return c;
    if (auto* ca = dyn_cast<ConstantArray>(c)) {
        SmallVector<Constant*, 8> elems;
        elems.reserve(ca->getNumOperands());
        for (unsigned idx = 0; idx < ca->getNumOperands(); idx++) {
            path.push_back(ctorB.getInt32(idx));
            elems.push_back(SplitGlobalInitAArch64(g, ca->getOperand(idx), path, ctorB, m, seen));
            path.pop_back();
        }
        return ConstantArray::get(ca->getType(), elems);
    }
    if (auto* cs = dyn_cast<ConstantStruct>(c)) {
        SmallVector<Constant*, 8> fields;
        fields.reserve(cs->getNumOperands());
        for (unsigned idx = 0; idx < cs->getNumOperands(); idx++) {
            path.push_back(ctorB.getInt32(idx));
            fields.push_back(SplitGlobalInitAArch64(g, cs->getOperand(idx), path, ctorB, m, seen));
            path.pop_back();
        }
        return ConstantStruct::get(cs->getType(), fields);
    }
    Value* val = MaterializeConstantAArch64(ctorB, m, c, seen, false);
    Value* slot = path.size() == 1 ? static_cast<Value*>(&g) : ctorB.CreateInBoundsGEP(g.getValueType(), &g, path);
    ctorB.CreateStore(val, slot);
    return Constant::getNullValue(c->getType());
}

// an 8-byte pointer for v (a 4-byte one converted; others as they are)
Value* To64(IRBuilder<>& b, Module& m, Value* v, bool isAArch64) {
    return Is32(v->getType()) ? CastAsInts(b, m, v, Ptr0Of(b, v->getType()), isAArch64) : v;
}

FunctionType* WidenP32ParamTypes(FunctionType* ft) {
    bool any = false;
    for (Type* pt : ft->params()) {
        if (pt->isPointerTy() && Is32(pt->getPointerAddressSpace())) {
            any = true;
            break;
        }
    }
    if (!any) return ft;
    SmallVector<Type*, 8> params;
    params.reserve(ft->getNumParams());
    Type* ptr0 = PointerType::get(ft->getContext(), 0);
    for (Type* pt : ft->params()) {
        params.push_back((pt->isPointerTy() && Is32(pt->getPointerAddressSpace())) ? ptr0 : pt);
    }
    return FunctionType::get(ft->getReturnType(), params, ft->isVarArg());
}

// AArch64 ABI normalization: 610+ game C functions define pointer parameters as `T * P32` (`ptr addrspace(271)`),
// while callers across other TUs declare them as `void f();` or `void f(T *);` (passing 64-bit `ptr addrspace(0)` in
// `x0..x7` and 8-byte stack slots at index >= 8) or occasionally `void f(s32);` (passing 32-bit encoded words in
// `w0..w7`). Normalizing all `ptr addrspace(270/271)` parameter slots to `ptr addrspace(0)` on functions and call
// sites, and converting incoming `ptr` args to `ptr addrspace(270/271)` at callee entry via AddrSpaceCast (which
// FixFunction lowers to range-guarded EncodePtr64ToI32), makes all three caller styles (64-bit `T *`, `T * P32`, and
// 32-bit `s32` in GPRs) ABI-compatible.
bool NormalizeP32ParamsAArch64(Module& m) {
    LLVMContext& ctx = m.getContext();
    Type* ptr0 = PointerType::get(ctx, 0);
    bool changed = false;

    SmallVector<CallBase*, 32> calls;
    for (Function& f : m) {
        if (f.isDeclaration()) continue;
        for (Instruction& i : instructions(f)) {
            if (auto* cb = dyn_cast<CallBase>(&i); cb && !cb->isInlineAsm()) {
                if (Function* callee = cb->getCalledFunction(); callee && callee->isIntrinsic()) continue;
                FunctionType* oldFT = cb->getFunctionType();
                FunctionType* newFT = WidenP32ParamTypes(oldFT);
                bool hasP32Arg = (newFT != oldFT);
                if (!hasP32Arg) {
                    for (Value* arg : cb->args()) {
                        if (arg->getType()->isPointerTy() && Is32(arg->getType()->getPointerAddressSpace())) {
                            hasP32Arg = true;
                            break;
                        }
                    }
                }
                if (hasP32Arg) calls.push_back(cb);
            }
        }
    }

    for (CallBase* cb : calls) {
        FunctionType* newFT = WidenP32ParamTypes(cb->getFunctionType());
        SmallVector<Value*, 8> newArgs;
        newArgs.reserve(cb->arg_size());
        for (Value* arg : cb->args()) {
            if (arg->getType()->isPointerTy() && Is32(arg->getType()->getPointerAddressSpace())) {
                newArgs.push_back(new AddrSpaceCastInst(arg, ptr0, "", cb->getIterator()));
            } else {
                newArgs.push_back(arg);
            }
        }
        SmallVector<OperandBundleDef, 2> bundles;
        cb->getOperandBundlesAsDefs(bundles);
        CallBase* repl = nullptr;
        if (auto* ci = dyn_cast<CallInst>(cb)) {
            auto* nci = CallInst::Create(newFT, ci->getCalledOperand(), newArgs, bundles, "", ci->getIterator());
            nci->setTailCallKind(ci->getTailCallKind());
            repl = nci;
        } else if (auto* ii = dyn_cast<InvokeInst>(cb)) {
            repl = InvokeInst::Create(newFT, ii->getCalledOperand(), ii->getNormalDest(), ii->getUnwindDest(), newArgs,
                                      bundles, "", ii->getIterator());
        }
        if (repl) {
            repl->setCallingConv(cb->getCallingConv());
            repl->setAttributes(cb->getAttributes());
            repl->copyMetadata(*cb);
            repl->takeName(cb);
            cb->replaceAllUsesWith(repl);
            cb->eraseFromParent();
            changed = true;
        }
    }

    SmallVector<Function*, 16> fns;
    for (Function& f : m) {
        if (!f.isIntrinsic() && WidenP32ParamTypes(f.getFunctionType()) != f.getFunctionType()) fns.push_back(&f);
    }

    for (Function* oldFn : fns) {
        FunctionType* newFT = WidenP32ParamTypes(oldFn->getFunctionType());
        Function* newFn = Function::Create(newFT, oldFn->getLinkage(), oldFn->getAddressSpace(), "", &m);
        newFn->copyAttributesFrom(oldFn);
        newFn->takeName(oldFn);
        newFn->setComdat(oldFn->getComdat());
        if (!oldFn->isDeclaration()) {
            SmallVector<std::pair<unsigned, MDNode*>, 4> mds;
            oldFn->getAllMetadata(mds);
            for (auto& kv : mds) newFn->addMetadata(kv.first, *kv.second);
            newFn->splice(newFn->begin(), oldFn);
            BasicBlock::iterator insertPt = newFn->getEntryBlock().getFirstInsertionPt();
            auto newIt = newFn->arg_begin();
            for (Argument& oldArg : oldFn->args()) {
                Argument& newArg = *newIt++;
                newArg.takeName(&oldArg);
                if (oldArg.getType()->isPointerTy() && Is32(oldArg.getType()->getPointerAddressSpace())) {
                    // Remove pointer-size-sensitive param attributes if any were attached to the 32-bit pointer param
                    auto* asc = new AddrSpaceCastInst(&newArg, oldArg.getType(), newArg.getName() + ".p32", insertPt);
                    oldArg.replaceAllUsesWith(asc);
                } else {
                    oldArg.replaceAllUsesWith(&newArg);
                }
            }
        }
        oldFn->replaceAllUsesWith(newFn);
        oldFn->eraseFromParent();
        changed = true;
    }

    return changed;
}

bool FixFunction(Function& f, Module& m, DenseMap<Constant*, Constant*>& done, DenseMap<Constant*, bool>& seen,
                 bool isAArch64) {
    if (isAArch64 && IsPtr32RuntimeHelper(f.getName())) return false;
    bool changed = false;

    // On AArch64, callers to N64 `func_*` pass `ptr` arguments as zero-extended 32-bit encoded addresses
    // (`0x00000000_90XXXXXX`) so unprototyped calls into `s32` parameters receive the encoded 32-bit value in `w0..w7`.
    // Decode any incoming `ptr0` formal parameter on an N64 `func_*` definition back to a 64-bit host pointer at entry.
    if (isAArch64 && IsN64FuncName(f.getName()) && IsInXg2GameSection(f) && !f.isDeclaration()) {
        SmallVector<Argument*, 4> ptrArgs;
        for (Argument& arg : f.args()) {
            if (!arg.use_empty() && IsPtr0(arg.getType()) && !arg.getType()->isVectorTy()) ptrArgs.push_back(&arg);
        }
        if (!ptrArgs.empty()) {
            IRBuilder<> eb(&*f.getEntryBlock().getFirstInsertionPt());
            Type* i64 = eb.getInt64Ty();
            Type* i32 = eb.getInt32Ty();
            for (Argument* arg : ptrArgs) {
                auto* p2i = new PtrToIntInst(arg, i64, "", eb.GetInsertPoint());
                Value* hi32 = eb.CreateLShr(p2i, 32);
                Value* is32 = eb.CreateOr(eb.CreateICmpEQ(hi32, ConstantInt::get(i64, 0)),
                                          eb.CreateICmpEQ(hi32, ConstantInt::get(i64, 0xFFFFFFFFULL)));
                Value* decoded = DecodeI32ToPtr64(eb, m, eb.CreateTrunc(p2i, i32), arg->getType());
                auto* sel = cast<Instruction>(eb.CreateSelect(is32, decoded, arg, arg->getName() + ".host"));
                arg->replaceUsesWithIf(sel, [&](Use& u) { return u.getUser() != p2i && u.getUser() != sel; });
                changed = true;
            }
        }
    }

    SmallVector<Instruction*, 16> work;
    for (Instruction& i : instructions(f)) work.push_back(&i);
    DenseMap<std::pair<BasicBlock*, Constant*>, Value*> phiCache;

    // Preserve explicit `u - g_xg2_ptr_base` subtractions from hand-written `xg2_p32_encode` when InstCombine folds
    // `(uint32_t)(u - g_xg2_ptr_base)` into `sub i32 (ptrtoint/trunc ptr), (trunc g_xg2_ptr_base)`, so base is not
    // subtracted twice.
    if (isAArch64) {
        for (Instruction* i : work) {
            if (i->getOpcode() != Instruction::Sub || !IsTruncOfPtrBase(i->getOperand(1))) continue;
            Value* lhs = i->getOperand(0);
            IRBuilder<> sb(i);
            if (auto* p2i = dyn_cast<PtrToIntInst>(lhs);
                p2i && IsPtr0(p2i->getPointerOperand()->getType()) && p2i->getType()->getScalarSizeInBits() == 32) {
                Value* u64 = sb.CreatePtrToInt(p2i->getPointerOperand(), IntOf(sb, p2i->getType(), 64));
                i->setOperand(0, sb.CreateTrunc(u64, p2i->getType()));
                changed = true;
            } else if (auto* tr = dyn_cast<TruncInst>(lhs); tr && tr->getDestTy()->getScalarSizeInBits() == 32) {
                if (auto* p2i64 = dyn_cast<PtrToIntInst>(tr->getOperand(0));
                    p2i64 && IsPtr0(p2i64->getPointerOperand()->getType()) &&
                    p2i64->getType()->getScalarSizeInBits() == 64) {
                    i->setOperand(0, sb.CreateTrunc(p2i64, tr->getType()));
                    changed = true;
                }
            } else if (auto* ce = dyn_cast<ConstantExpr>(lhs); ce && IsConstPtr0ToI32(ce)) {
                Value* ptrOp = ce->getOpcode() == Instruction::Trunc
                                   ? cast<ConstantExpr>(ce->getOperand(0))->getOperand(0)
                                   : ce->getOperand(0);
                auto* u64 = new PtrToIntInst(ptrOp, IntOf(sb, ce->getType(), 64), "", i->getIterator());
                auto* raw32 = new TruncInst(u64, ce->getType(), "", i->getIterator());
                i->setOperand(0, raw32);
                changed = true;
            }
        }
    }

    for (Instruction* i : work) {
        // constant operands holding a size conversion (an address stored as 4 bytes, a vector of them, or on AArch64
        // a constant ptrtoint/inttoptr size cast)
        const bool inGameSec = IsInXg2GameSection(f);
        if (auto* phi = dyn_cast<PHINode>(i)) {
            for (unsigned k = 0; k < phi->getNumIncomingValues(); k++) {
                auto* c = dyn_cast<Constant>(phi->getIncomingValue(k));
                if (!c || isa<GlobalValue>(c) || !HasSizeCast(c, seen, isAArch64, inGameSec)) continue;
                if (!isAArch64) {
                    Constant* fixed = FixConstantX86(c, done);
                    if (fixed != c) phi->setIncomingValue(k, fixed), changed = true;
                } else {
                    BasicBlock* pred = phi->getIncomingBlock(k);
                    auto key = std::make_pair(pred, c);
                    Value* val = nullptr;
                    if (auto it = phiCache.find(key); it != phiCache.end()) {
                        val = it->second;
                    } else {
                        IRBuilder<> pb(pred->getTerminator());
                        val = MaterializeConstantAArch64(pb, m, c, seen, inGameSec);
                        phiCache[key] = val;
                    }
                    phi->setIncomingValue(k, val);
                    changed = true;
                }
            }
        } else {
            for (unsigned k = 0; k < i->getNumOperands(); k++) {
                if (isAArch64 && k == 0 && i->getOpcode() == Instruction::Sub && IsTruncOfPtrBase(i->getOperand(1)))
                    continue;
                auto* c = dyn_cast<Constant>(i->getOperand(k));
                if (!c || isa<GlobalValue>(c) || !HasSizeCast(c, seen, isAArch64, inGameSec)) continue;
                if (isAArch64) {
                    IRBuilder<> cb(i);
                    i->setOperand(k, MaterializeConstantAArch64(cb, m, c, seen, inGameSec));
                    changed = true;
                    continue;
                }
                if (auto* ce = dyn_cast<ConstantExpr>(c);
                    ce && ce->getOpcode() == Instruction::AddrSpaceCast && ce->getType()->isVectorTy()) {
                    IRBuilder<> cb(i);
                    i->setOperand(k, CastAsInts(cb, m, FixConstantX86(ce->getOperand(0), done), ce->getType(), false));
                    changed = true;
                    continue;
                }
                Constant* fixed = FixConstantX86(c, done);
                if (fixed != c) i->setOperand(k, fixed), changed = true;
            }
        }

        IRBuilder<> b(i);
        if (auto* asc = dyn_cast<AddrSpaceCastInst>(i)) {  // a size conversion: as integers
            if (IsSizeCast(asc->getSrcAddressSpace(), asc->getDestAddressSpace())) {
                Value* v = CastAsInts(b, m, asc->getPointerOperand(), asc->getType(), isAArch64);
                v->takeName(asc);
                asc->replaceAllUsesWith(v);
                asc->eraseFromParent();
                changed = true;
            }
        } else if (auto* mi = dyn_cast<MemIntrinsic>(i)) {  // copies and fills: on 8-byte pointers
            Value* src = isa<MemTransferInst>(mi) ? cast<MemTransferInst>(mi)->getRawSource() : nullptr;
            if (!Is32(mi->getRawDest()->getType()) && !(src && Is32(src->getType()))) continue;
            Value* dst = To64(b, m, mi->getRawDest(), isAArch64);
            Instruction* repl = nullptr;
            if (auto* ms = dyn_cast<MemSetInst>(mi)) {
                repl = (ms->getIntrinsicID() == Intrinsic::memset_inline)
                           ? b.CreateMemSetInline(dst, ms->getDestAlign(), ms->getValue(), ms->getLength(),
                                                  ms->isVolatile())
                           : b.CreateMemSet(dst, ms->getValue(), ms->getLength(), ms->getDestAlign(), ms->isVolatile());
            } else if (auto* mc = dyn_cast<MemCpyInst>(mi)) {
                repl = (mc->getIntrinsicID() == Intrinsic::memcpy_inline)
                           ? b.CreateMemCpyInline(dst, mc->getDestAlign(), To64(b, m, src, isAArch64),
                                                  mc->getSourceAlign(), mc->getLength(), mc->isVolatile())
                           : b.CreateMemCpy(dst, mc->getDestAlign(), To64(b, m, src, isAArch64), mc->getSourceAlign(),
                                            mc->getLength(), mc->isVolatile());
            } else if (auto* mm = dyn_cast<MemMoveInst>(mi)) {
                repl = b.CreateMemMove(dst, mm->getDestAlign(), To64(b, m, src, isAArch64), mm->getSourceAlign(),
                                       mm->getLength(), mm->isVolatile());
            }
            if (repl) {
                repl->copyMetadata(*mi);
                mi->eraseFromParent();
                changed = true;
            }
        } else if (auto* call = dyn_cast<CallBase>(i)) {
            if (isAArch64) {
                if (Function* callee = call->getCalledFunction()) {
                    if (callee->getName() == kPtrToI32Helper) {
                        Value* v = EncodePtr64ToI32(b, m, call->getArgOperand(0), call->getType());
                        v->takeName(call);
                        call->replaceAllUsesWith(v);
                        call->eraseFromParent();
                        changed = true;
                        continue;
                    }
                    if (callee->getName() == kI32ToPtrHelper) {
                        Value* v = DecodeI32ToPtr64(b, m, call->getArgOperand(0), call->getType());
                        v->takeName(call);
                        call->replaceAllUsesWith(v);
                        call->eraseFromParent();
                        changed = true;
                        continue;
                    }
                }
            }
            // a call through a 4-byte function pointer
            if (!call->getCalledFunction() && !call->isInlineAsm() && Is32(call->getCalledOperand()->getType())) {
                call->setCalledOperand(To64(b, m, call->getCalledOperand(), isAArch64));
                changed = true;
            }
            // On AArch64, encode 64-bit `ptr0` arguments passed to N64 `func_*` (or indirect game callbacks inside
            // `__xg2_text`) into zero-extended 32-bit encoded pointers (`0x00000000_90XXXXXX`), so callees expecting
            // `s32`/`u32` (via unprototyped C calls) and callees expecting `T*`/`T* P32` both receive valid values.
            if (isAArch64 && !call->isInlineAsm()) {
                Value* strippedCallee = call->getCalledOperand()->stripPointerCasts();
                auto* directFn = dyn_cast<Function>(strippedCallee);
                const bool targetsN64Func =
                    directFn ? IsN64FuncName(directFn->getName()) : IsInXg2GameSection(f);
                if (targetsN64Func) {
                    for (unsigned k = 0; k < call->arg_size(); k++) {
                        Value* arg = call->getArgOperand(k);
                        if (IsPtr0(arg->getType()) && !arg->getType()->isVectorTy()) {
                            Value* w32 = EncodePtr64ToI32(b, m, arg, b.getInt32Ty());
                            Value* z64 = b.CreateZExt(w32, b.getInt64Ty());
                            call->setArgOperand(k, b.CreateIntToPtr(z64, arg->getType()));
                            call->removeParamAttr(k, Attribute::Dereferenceable);
                            call->removeParamAttr(k, Attribute::DereferenceableOrNull);
                            call->removeParamAttr(k, Attribute::Alignment);
                            changed = true;
                        }
                    }
                    // On Darwin AArch64, variadic arguments (`...`) pass on the stack while K&R unprototyped calls
                    // (`void func_80066574();`) pass fixed arguments in registers x0..x7. Promote unprototyped or
                    // mismatched-arity calls to the two N64 variadic formatters (`func_80066574`, `func_80065958`,
                    // both taking 2 fixed args before `...`) to true variadic calls without modifying upstream C files.
                    if (directFn && call->arg_size() >= 2 &&
                        (directFn->getName() == "func_80066574" || directFn->getName() == "func_80065958")) {
                        FunctionType* curFTy = call->getFunctionType();
                        if (!curFTy->isVarArg() || curFTy->getNumParams() != 2) {
                            Type* fixedParams[2] = { call->getArgOperand(0)->getType(),
                                                     call->getArgOperand(1)->getType() };
                            FunctionType* varFTy = FunctionType::get(call->getType(), fixedParams, /*isVarArg=*/true);
                            SmallVector<Value*, 16> callArgs;
                            for (unsigned k = 0; k < call->arg_size(); k++) {
                                callArgs.push_back(call->getArgOperand(k));
                            }
                            CallInst* repl =
                                b.CreateCall(FunctionCallee(varFTy, call->getCalledOperand()), callArgs);
                            repl->setCallingConv(call->getCallingConv());
                            repl->copyMetadata(*call);
                            repl->takeName(call);
                            if (!call->getType()->isVoidTy()) {
                                call->replaceAllUsesWith(repl);
                            }
                            call->eraseFromParent();
                            changed = true;
                        }
                    }
                }
            }
        } else if (isAArch64) {
            if (auto* ld = dyn_cast<LoadInst>(i)) {
                if (Is32(ld->getPointerOperandType())) {
                    Value* ptr64 = To64(b, m, ld->getPointerOperand(), true);
                    auto* repl = b.CreateAlignedLoad(ld->getType(), ptr64, ld->getAlign(), ld->isVolatile());
                    repl->setAtomic(ld->getOrdering(), ld->getSyncScopeID());
                    repl->copyMetadata(*ld);
                    repl->takeName(ld);
                    ld->replaceAllUsesWith(repl);
                    ld->eraseFromParent();
                    changed = true;
                }
            } else if (auto* st = dyn_cast<StoreInst>(i)) {
                if (Is32(st->getPointerOperandType())) {
                    Value* ptr64 = To64(b, m, st->getPointerOperand(), true);
                    auto* repl =
                        b.CreateAlignedStore(st->getValueOperand(), ptr64, st->getAlign(), st->isVolatile());
                    repl->setAtomic(st->getOrdering(), st->getSyncScopeID());
                    repl->copyMetadata(*st);
                    st->eraseFromParent();
                    changed = true;
                }
            } else if (auto* rmw = dyn_cast<AtomicRMWInst>(i)) {
                if (Is32(rmw->getPointerOperand()->getType())) {
                    Value* ptr64 = To64(b, m, rmw->getPointerOperand(), true);
                    auto* repl = b.CreateAtomicRMW(rmw->getOperation(), ptr64, rmw->getValOperand(), rmw->getAlign(),
                                                   rmw->getOrdering(), rmw->getSyncScopeID());
                    repl->setVolatile(rmw->isVolatile());
                    repl->copyMetadata(*rmw);
                    repl->takeName(rmw);
                    rmw->replaceAllUsesWith(repl);
                    rmw->eraseFromParent();
                    changed = true;
                }
            } else if (auto* cx = dyn_cast<AtomicCmpXchgInst>(i)) {
                if (Is32(cx->getPointerOperand()->getType())) {
                    Value* ptr64 = To64(b, m, cx->getPointerOperand(), true);
                    auto* repl =
                        b.CreateAtomicCmpXchg(ptr64, cx->getCompareOperand(), cx->getNewValOperand(), cx->getAlign(),
                                              cx->getSuccessOrdering(), cx->getFailureOrdering(), cx->getSyncScopeID());
                    repl->setVolatile(cx->isVolatile());
                    repl->setWeak(cx->isWeak());
                    repl->copyMetadata(*cx);
                    repl->takeName(cx);
                    cx->replaceAllUsesWith(repl);
                    cx->eraseFromParent();
                    changed = true;
                }
            } else if (auto* p2i = dyn_cast<PtrToIntInst>(i)) {
                if (IsInXg2GameSection(f) && IsPtr0(p2i->getPointerOperand()->getType()) &&
                    p2i->getType()->getScalarSizeInBits() == 32) {
                    Value* v = EncodePtr64ToI32(b, m, p2i->getPointerOperand(), p2i->getType());
                    v->takeName(p2i);
                    p2i->replaceAllUsesWith(v);
                    p2i->eraseFromParent();
                    changed = true;
                }
            } else if (auto* tr = dyn_cast<TruncInst>(i)) {
                if (IsInXg2GameSection(f) && tr->getDestTy()->getScalarSizeInBits() == 32) {
                    if (auto* p2i64 = dyn_cast<PtrToIntInst>(tr->getOperand(0));
                        p2i64 && IsPtr0(p2i64->getPointerOperand()->getType()) &&
                        p2i64->getType()->getScalarSizeInBits() == 64) {
                        Value* v = EncodeU64ToI32(b, m, p2i64, tr->getType());
                        v->takeName(tr);
                        tr->replaceAllUsesWith(v);
                        tr->eraseFromParent();
                        changed = true;
                    }
                }
            } else if (auto* i2p = dyn_cast<IntToPtrInst>(i)) {
                if (IsInXg2GameSection(f)) {
                    if (Value* w32 = ExtractI32ForIntToPtr(i2p)) {
                        Value* v = DecodeI32ToPtr64(b, m, w32, i2p->getType());
                        v->takeName(i2p);
                        i2p->replaceAllUsesWith(v);
                        i2p->eraseFromParent();
                        changed = true;
                    }
                }
            }
        }
    }
    if (changed && isAArch64) f.removeFnAttr(Attribute::Memory);
    return changed;
}

struct Ptr32Pass : PassInfoMixin<Ptr32Pass> {
    PreservedAnalyses run(Module& m, ModuleAnalysisManager&) {
        const bool isAArch64 = Triple(m.getTargetTriple()).isAArch64();
        DenseMap<Constant*, Constant*> done;
        DenseMap<Constant*, bool> seen;
        bool changed = false;

        if (!isAArch64) {
            for (GlobalVariable& g : m.globals()) {
                if (!g.hasInitializer() || !HasSizeCast(g.getInitializer(), seen, false)) continue;
                g.setInitializer(FixConstantX86(g.getInitializer(), done));
                changed = true;
            }
        } else {
            changed |= NormalizeP32ParamsAArch64(m);
            SmallVector<GlobalVariable*, 8> initGlobals;
            for (GlobalVariable& g : m.globals()) {
                if (g.hasInitializer() && HasSizeCast(g.getInitializer(), seen, true, false)) initGlobals.push_back(&g);
            }
            Function* ctorFn = nullptr;
            if (!initGlobals.empty()) {
                LLVMContext& ctx = m.getContext();
                FunctionType* fnTy = FunctionType::get(Type::getVoidTy(ctx), false);
                ctorFn = Function::Create(fnTy, GlobalValue::InternalLinkage, "xg2_ptr32_global_init", &m);
                BasicBlock* entry = BasicBlock::Create(ctx, "entry", ctorFn);
                IRBuilder<> ctorB(entry);
                // Ensure g_xg2_ptr_base is initialized even if Darwin ld-prime runs this TU's __mod_init_func ahead of
                // lowmem.cpp's constructor; a weak no-op fallback keeps standalone binaries without lowmem.cpp linkable.
                FunctionCallee initBase = m.getOrInsertFunction("xg2_init_ptr_base", fnTy);
                if (auto* initFn = dyn_cast<Function>(initBase.getCallee()); initFn && initFn->isDeclaration()) {
                    initFn->setLinkage(GlobalValue::WeakAnyLinkage);
                    initFn->addFnAttr(Attribute::NoInline);
                    BasicBlock* wb = BasicBlock::Create(ctx, "entry", initFn);
                    IRBuilder<>(wb).CreateRetVoid();
                }
                ctorB.CreateCall(initBase);
                for (GlobalVariable* g : initGlobals) {
                    SmallVector<Value*, 4> path = {ctorB.getInt32(0)};
                    g->setInitializer(SplitGlobalInitAArch64(*g, g->getInitializer(), path, ctorB, m, seen));
                    g->setConstant(false);  // writable in __DATA so priority-200 constructor can populate it
                }
                ctorB.CreateRetVoid();
                appendToGlobalCtors(m, ctorFn, 200);
                changed = true;
            }
            DenseMap<Constant*, bool> seenFn;
            for (Function& f : m) {
                if (&f == ctorFn || f.isDeclaration()) continue;
                seenFn.clear();
                changed |= FixFunction(f, m, done, seenFn, true);
            }
            for (StringRef helperName : {kPtrToI32Helper, kI32ToPtrHelper}) {
                if (Function* fn = m.getFunction(helperName); fn && fn->use_empty()) {
                    fn->eraseFromParent();
                    changed = true;
                }
            }
            return changed ? PreservedAnalyses::none() : PreservedAnalyses::all();
        }

        for (Function& f : m)
            if (!f.isDeclaration()) changed |= FixFunction(f, m, done, seen, false);
        return changed ? PreservedAnalyses::none() : PreservedAnalyses::all();
    }
};

// declared arrays: no alignment beyond their element type's (the ABI's large-array rule undone; see the top)
struct ArrayAlignPass : PassInfoMixin<ArrayAlignPass> {
    PreservedAnalyses run(Module& m, ModuleAnalysisManager&) {
        const DataLayout& dl = m.getDataLayout();
        DenseMap<const Value*, Align> lowered;
        for (GlobalVariable& g : m.globals()) {
            auto* at = dyn_cast<ArrayType>(g.getValueType());
            if (!g.isDeclaration() || !at) continue;
            const Align own = dl.getABITypeAlign(at->getElementType());
            if (g.getAlign() && *g.getAlign() > own) {
                g.setAlignment(own);
                lowered[&g] = own;
            }
        }
        if (lowered.empty()) return PreservedAnalyses::all();
        // an access at offset o into an object aligned to A is aligned to min(A, o's lowest set bit); clang worked it
        // out with 16 for A, so the smaller of its answer and the object's real alignment is the right one
        // (through selects and phis too: `(c ? D_a : D_b)[0]`)
        auto limit = [&](const Value* ptr) -> std::optional<Align> {
            SmallVector<const Value*, 4> objs;
            getUnderlyingObjects(ptr, objs);
            std::optional<Align> r;
            for (const Value* o : objs)
                if (auto it = lowered.find(o); it != lowered.end()) r = r ? std::min(*r, it->second) : it->second;
            return r;
        };
        for (Function& f : m) {
            for (Instruction& i : instructions(f)) {
                if (auto* ld = dyn_cast<LoadInst>(&i)) {
                    if (auto a = limit(ld->getPointerOperand())) ld->setAlignment(std::min(ld->getAlign(), *a));
                } else if (auto* st = dyn_cast<StoreInst>(&i)) {
                    if (auto a = limit(st->getPointerOperand())) st->setAlignment(std::min(st->getAlign(), *a));
                } else if (auto* rmw = dyn_cast<AtomicRMWInst>(&i)) {
                    if (auto a = limit(rmw->getPointerOperand())) rmw->setAlignment(std::min(rmw->getAlign(), *a));
                } else if (auto* cx = dyn_cast<AtomicCmpXchgInst>(&i)) {
                    if (auto a = limit(cx->getPointerOperand())) cx->setAlignment(std::min(cx->getAlign(), *a));
                } else if (auto* mi = dyn_cast<MemIntrinsic>(&i)) {
                    if (auto a = limit(mi->getRawDest())) mi->setDestAlignment(std::min(mi->getDestAlign().valueOrOne(), *a));
                    if (auto* mt = dyn_cast<MemTransferInst>(mi))
                        if (auto a = limit(mt->getRawSource()))
                            mt->setSourceAlignment(std::min(mt->getSourceAlign().valueOrOne(), *a));
                }
            }
        }
        return PreservedAnalyses::none();
    }
};

// a function widens its own small parameters (see the top)
struct OwnWideningPass : PassInfoMixin<OwnWideningPass> {
    PreservedAnalyses run(Module& m, ModuleAnalysisManager&) {
        bool changed = false;
        for (Function& f : m) {
            if (f.isDeclaration()) continue;
            for (Argument& a : f.args()) {
                for (Attribute::AttrKind k : { Attribute::SExt, Attribute::ZExt }) {
                    if (!a.hasAttribute(k)) continue;
                    a.removeAttr(k);
                    changed = true;
                }
            }
        }
        return changed ? PreservedAnalyses::none() : PreservedAnalyses::all();
    }
};

}  // namespace

extern "C" LLVM_ATTRIBUTE_WEAK PassPluginLibraryInfo llvmGetPassPluginInfo() {
    return { LLVM_PLUGIN_API_VERSION, "xg2-ptr32", "1", [](PassBuilder& pb) {
                pb.registerPipelineStartEPCallback(
                    [](ModulePassManager& mpm, OptimizationLevel) {
                        mpm.addPass(AArch64CastCapturePass());
                        mpm.addPass(ArrayAlignPass());
                        mpm.addPass(OwnWideningPass());
                    });
                pb.registerOptimizerLastEPCallback(
                    [](ModulePassManager& mpm, OptimizationLevel, ThinOrFullLTOPhase) { mpm.addPass(Ptr32Pass()); });
            } };
}
