// A hooked function can lie across the end of a memory page. Both pages must become writable for the hook, or the
// process crashes while it is written, and both must be protected again afterwards.
#define SNARE_STATIC
#define SNARE_IMPLEMENTATION
#include "libsnare.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

static void require(bool condition, const char* message)
{
    if (condition) return;
    fprintf(stderr, "%s\n", message);
    exit(1);
}

#ifdef _WIN32
static size_t page_size(void)
{
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    return info.dwPageSize;
}

static uint8_t* two_pages(void)
{
    return VirtualAlloc(NULL, 2 * page_size(), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
}

static bool make_code(uint8_t* pages)
{
    DWORD old;
    return VirtualProtect(pages, 2 * page_size(), PAGE_EXECUTE_READ, &old) && FlushInstructionCache(GetCurrentProcess(), pages, 2 * page_size());
}

static bool is_writable(uint8_t* address)
{
    MEMORY_BASIC_INFORMATION info;
    return VirtualQuery(address, &info, sizeof(info)) && (info.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE));
}
#else
static size_t page_size(void)
{
    return (size_t)sysconf(_SC_PAGESIZE);
}

static uint8_t* two_pages(void)
{
    void* pages = mmap(NULL, 2 * page_size(), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    return pages == MAP_FAILED ? NULL : pages;
}

static bool make_code(uint8_t* pages)
{
    __builtin___clear_cache((char*)pages, (char*)pages + 2 * page_size());
    return mprotect(pages, 2 * page_size(), PROT_READ | PROT_EXEC) == 0;
}

// Lets a child process try, so that a refused write doesn't end the test.
static bool is_writable(uint8_t* address)
{
    const pid_t child = fork();
    if (child == 0) {
        signal(SIGSEGV, SIG_DFL);
        signal(SIGBUS, SIG_DFL);
        *(volatile uint8_t*)address = 0;
        _exit(0);
    }
    int status = 0;
    require(child > 0 && waitpid(child, &status, 0) == child, "Could not start a child process");
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
#endif

typedef int (*number_function)(void);

static int hooked_number(void)
{
    return 2;
}

// Puts a function that returns 1 across the end of the first page, inside the bytes that a hook replaces.
static uint8_t* function_at_page_end(uint8_t* pages)
{
#ifdef SNARE_ARM64
    const uint32_t code[] = { 0x52800020 /* mov w0, #1 */, 0xD503201F /* nop */, 0xD503201F, 0xD503201F, 0xD65F03C0 /* ret */ };
    uint8_t* function = pages + page_size() - 8;
#else
    const uint8_t code[] = { 0xB8, 1, 0, 0, 0 /* mov eax, 1 */, 0xC3 /* ret */ };
    uint8_t* function = pages + page_size() - 2;
#endif
    memcpy(function, code, sizeof(code));
    return function;
}

static void run_protection(uint8_t* pages)
{
    uint8_t* function = function_at_page_end(pages);
    uint8_t* last = function + JMP_INSN_LEN - 1;
    require(last >= pages + page_size(), "The bytes don't cross the page end");
    require(make_code(pages) && !is_writable(function) && !is_writable(last), "Could not protect the pages");

#ifdef _WIN32
    require(snare_unprotect(function, JMP_INSN_LEN) != NULL, "snare_unprotect failed");
#else
    // Not snare_unprotect(): macOS on ARM refuses memory that is writable and executable at once.
    require(snare_protect(function, JMP_INSN_LEN, PROT_READ | PROT_WRITE) == 0, "snare_protect failed");
#endif
    require(is_writable(function), "The first page is not writable");
    require(is_writable(last), "The second page is not writable");

#ifndef _WIN32
    require(snare_protect(function, JMP_INSN_LEN, PROT_READ | PROT_EXEC) == 0, "snare_protect failed");
    require(!is_writable(function), "The first page is still writable");
    require(!is_writable(last), "The second page is still writable");
#endif
}

// Makes the processor see changed code. Intel ones do that by themselves.
static void code_changed(void* code, size_t size)
{
#ifdef __aarch64__
    __builtin___clear_cache((char*)code, (char*)code + size);
#else
    (void)code;
    (void)size;
#endif
}

static void run_hook(uint8_t* pages)
{
    uint8_t* function = function_at_page_end(pages);
    require(make_code(pages), "Could not protect the pages");
    const number_function call = (number_function)(void*)function;
    require(call() == 1, "The test function doesn't work");

    snare_inline_t hook = snare_inline_new(function, (void*)hooked_number);
#if defined SNARE_ARM64 && defined SNARE_MACOS
    if (!hook) exit(77); // no memory that is writable and executable at once there, so no inline hooks
#endif
    require(hook != NULL, "Could not create the hook");
    require(snare_inline_install(hook) == 0, "Could not install the hook");
    code_changed(function, JMP_INSN_LEN);
    code_changed(snare_inline_get_trampoline(hook), MAX_TRAMPOLINE_LEN);
    require(call() == 2, "The hook isn't called");
    require(((number_function)snare_inline_get_trampoline(hook))() == 1, "The original can't be called");

    require(snare_inline_remove(hook) == 0, "Could not remove the hook");
    code_changed(function, JMP_INSN_LEN);
    require(call() == 1, "The original isn't back");
    snare_inline_free(hook);
}

int main(int argc, char** argv)
{
    const char* mode = argc == 2 ? argv[1] : "";
    require(!strcmp(mode, "protection") || !strcmp(mode, "hook"), "Expected a test mode");
    uint8_t* pages = two_pages();
    require(pages != NULL, "Could not get memory");
    printf("page size %zu\n", page_size());
    fflush(NULL);
    if (!strcmp(mode, "protection")) run_protection(pages);
    else run_hook(pages);
    return 0;
}
