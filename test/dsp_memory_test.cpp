// Linux DSP memory lifecycle probe. Runs without firmware or the MPC host.
#include "dsp56kEmu/assembler.h"
#include "xtLib/xtDSP.h"

#include <array>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <sys/mman.h>
#include <unistd.h>

namespace
{
void require(bool ok, const char* message)
{
    if (!ok)
    {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

bool unmapped(void* address, size_t pageSize)
{
    unsigned char status = 0;
    return mincore(address, pageSize, &status) == -1 && errno == ENOMEM;
}

size_t descriptors()
{
    return std::distance(std::filesystem::directory_iterator("/proc/self/fd"),
                         std::filesystem::directory_iterator());
}

void checkProgramWrites(const dsp56k::DefaultMemoryValidator& validator)
{
    using namespace dsp56k;
    constexpr TWord pc = 0x100;
    Memory memory(validator, 0x4000);
    PeripheralsNop periphX, periphY;
    DSP dsp(memory, &periphX, &periphY);
    Assembler assembler;
    auto config = dsp.getJit().getConfig();
    config.maxInstructionsPerBlock = 1;
    dsp.getJit().setConfig(config);

    auto execute = [&](const char* instruction, TWord expected, bool interpreter)
    {
        const auto opcode = assembler.assemble(instruction);
        require(opcode.success(), "Assemble test instruction");
        for (size_t i = 0; i < opcode.wordCount; ++i)
            require(dsp.memWriteP(pc + static_cast<TWord>(i), opcode.word[i]), "Write P memory");
        dsp.setPC(pc);
        if (interpreter)
            dsp.execInterpreter();
        else
            dsp.exec();
        require(dsp.regs().r[0].toWord() == expected, "Run updated instruction from the same address");
    };

    execute("move #$12,r0", 0x12, false);
    execute("move #$34,r0", 0x34, false);
    execute("move #$56,r0", 0x56, true);
    execute("move #$78,r0", 0x78, true);
}
}

int main()
{
    using namespace dsp56k;
    const auto pageSizeResult = sysconf(_SC_PAGESIZE);
    require(pageSizeResult > 0, "Read system page size");
    const auto pageSize = static_cast<size_t>(pageSizeResult);
    const auto initialDescriptors = descriptors();
    {
        MmuHelper mmu;
        auto* base = mmu.reserveAddressRange(pageSize * 2);
        require(base, "Reserve for failed backing store");
        require(!mmu.createBackingStore(std::numeric_limits<size_t>::max()), "Reject invalid backing size");
        require(descriptors() == initialDescriptors, "Close backing descriptor on failure");
        mmu.releaseAll();
        require(unmapped(base, pageSize), "Release reservation after backing failure");
    }
    {
        MmuHelper mmu;
        auto* base = mmu.reserveAddressRange(pageSize * 2);
        require(base && mmu.createBackingStore(pageSize), "Reserve for partial mapping");
        require(mmu.mapRegion(0, pageSize, base), "Map first page");
        require(!mmu.mapRegion(1, pageSize, base + pageSize), "Reject unaligned backing offset");
        mmu.releaseAll();
        require(unmapped(base, pageSize) && unmapped(base + pageSize, pageSize), "Release both the view and remaining reservation");
    }
    const DefaultMemoryValidator validator;
    {
        Memory fallback(validator, 32, 64, 1);
        require(!fallback.hasMmuSupport(), "Unaligned layout should use fallback storage");
        EMemArea area = MemArea_X;
        TWord address = 8;
        require(fallback.dspWrite(area, address, 0x123456), "Write to fallback storage");
        require(fallback.get(MemArea_P, 8) == 0x123456, "Fallback preserves bridged memory");
    }
    for (int cycle = 0; cycle < 3; ++cycle)
    {
        std::array<std::unique_ptr<Memory>, 4> instances;
        std::array<TWord*, instances.size()> views;
        for (size_t i = 0; i < instances.size(); ++i)
        {
            instances[i] = std::make_unique<Memory>(validator, xt::DSP::g_pMemSize, xt::DSP::g_xyMemSize, xt::DSP::g_bridgedAddr);
            require(instances[i]->hasMmuSupport(), "Map XT DSP layout");
            auto* x = instances[i]->getMemAreaPtr(MemArea_X);
            auto* y = instances[i]->getMemAreaPtr(MemArea_Y);
            auto* p = instances[i]->getMemAreaPtr(MemArea_P);
            views[i] = x;
            constexpr auto bridge = xt::DSP::g_bridgedAddr;
            constexpr auto scratch = xt::DSP::g_xyMemSize;
            unsigned char status = 0;
            require(mincore(x + scratch, pageSize, &status) == 0 && !(status & 1), "Scratch page starts nonresident");
            x[bridge] = static_cast<TWord>(i + 1);
            require(y[bridge] == x[bridge] && p[bridge] == x[bridge], "Share X/Y/P backing within an instance");
            p[scratch] = 0x123456;
            require(x[scratch] == 0x123456, "Scratch aliases are readable and writable");
        }
        for (size_t i = 0; i < instances.size(); ++i)
        {
            require(views[i][xt::DSP::g_bridgedAddr] == i + 1, "Keep DSP state private between instances");
            instances[i].reset();
            require(unmapped(views[i], pageSize), "Unmap the released DSP");
        }
        require(descriptors() == initialDescriptors, "Release backing descriptors after all instances close");
    }
    checkProgramWrites(validator);
    std::cout << "DSP mapping, fallback, teardown and code invalidation: OK\n";
}
