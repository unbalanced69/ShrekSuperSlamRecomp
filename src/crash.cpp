// A crash on Windows prints the exception and a symbolised stack to stderr (DbgHelp and the launcher's PDB), so a
// headless run that dies says where. Nothing here on other platforms.
#if defined(_WIN32)
#include <windows.h>
#include <dbghelp.h>

#include <cstdio>
#include <cstdlib>
#include <exception>

namespace
{
    // An exception nothing caught: say what it was before the process ends.
    [[noreturn]] void onTerminate()
    {
        try
        {
            if (const std::exception_ptr e = std::current_exception())
                std::rethrow_exception(e);
            std::fprintf(stderr, "shrek-recomp: CRASH: std::terminate with no exception\n");
        }
        catch (const std::exception &e)
        {
            std::fprintf(stderr, "shrek-recomp: CRASH: uncaught exception: %s\n", e.what());
        }
        catch (...)
        {
            std::fprintf(stderr, "shrek-recomp: CRASH: uncaught exception of an unknown type\n");
        }
        std::fflush(stderr);
        std::_Exit(3);
    }
    const bool terminateInstalled = (std::set_terminate(onTerminate), true);

    void printFrame(HANDLE process, DWORD64 address, int n)
    {
        alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 512];
        auto *sym = reinterpret_cast<SYMBOL_INFO *>(buffer);
        sym->SizeOfStruct = sizeof(SYMBOL_INFO);
        sym->MaxNameLen = 511;
        DWORD64 offset = 0;
        IMAGEHLP_LINE64 line{};
        line.SizeOfStruct = sizeof(line);
        DWORD lineOffset = 0;
        const bool named = SymFromAddr(process, address, &offset, sym);
        const bool lined = SymGetLineFromAddr64(process, address, &lineOffset, &line);
        std::fprintf(stderr, "  #%-2d 0x%016llx %s+0x%llx", n, static_cast<unsigned long long>(address),
                     named ? sym->Name : "?", static_cast<unsigned long long>(offset));
        if (lined)
            std::fprintf(stderr, " (%s:%lu)", line.FileName, static_cast<unsigned long>(line.LineNumber));
        std::fputc('\n', stderr);
    }

    LONG WINAPI onCrash(EXCEPTION_POINTERS *p)
    {
        const EXCEPTION_RECORD *r = p->ExceptionRecord;
        // First chance: only the faults a run cannot survive (C++ exceptions and the like go their way).
        if (r->ExceptionCode != EXCEPTION_ACCESS_VIOLATION && r->ExceptionCode != EXCEPTION_STACK_OVERFLOW &&
            r->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION && r->ExceptionCode != EXCEPTION_INT_DIVIDE_BY_ZERO)
            return EXCEPTION_CONTINUE_SEARCH;
        std::fprintf(stderr, "shrek-recomp: CRASH: exception 0x%08lx at 0x%p", static_cast<unsigned long>(r->ExceptionCode),
                     r->ExceptionAddress);
        if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2)
            std::fprintf(stderr, " (%s 0x%llx)", r->ExceptionInformation[0] ? "writing" : "reading",
                         static_cast<unsigned long long>(r->ExceptionInformation[1]));
        std::fputc('\n', stderr);
        HANDLE process = GetCurrentProcess();
        SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
        SymInitialize(process, nullptr, TRUE);
        CONTEXT ctx = *p->ContextRecord;
        STACKFRAME64 frame{};
        frame.AddrPC.Offset = ctx.Rip, frame.AddrPC.Mode = AddrModeFlat;
        frame.AddrFrame.Offset = ctx.Rbp, frame.AddrFrame.Mode = AddrModeFlat;
        frame.AddrStack.Offset = ctx.Rsp, frame.AddrStack.Mode = AddrModeFlat;
        for (int n = 0; n < 32; ++n)
        {
            printFrame(process, frame.AddrPC.Offset, n);
            if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, GetCurrentThread(), &frame, &ctx, nullptr,
                             SymFunctionTableAccess64, SymGetModuleBase64, nullptr) ||
                !frame.AddrPC.Offset)
                break;
        }
        std::fflush(stderr);
        TerminateProcess(process, 3);
        return EXCEPTION_CONTINUE_SEARCH;
    }

    // A vectored handler sees the fault before any frame's handler could swallow or mangle it.
    const bool installed = (AddVectoredExceptionHandler(1, onCrash), true);
}
#endif
