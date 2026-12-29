#include "profiler/switch_cpu_profiler.h"

#include <switch.h>

#include <unistd.h>

#include <algorithm>
#include <rex/cold_sort.h>  // port 1499
#include <rex/table_at_need.h>  // port 1921
#include <cstdarg>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// The executable's first instruction (libnx crt0), address 0 of the ELF: code offsets are relative to it.
// (__start__, used before, is an absolute linker symbol that is never relocated: it gave a base of 0, so
// every sample fell outside the module and was dropped.)
extern "C" char _start;

namespace
{
    constexpr int MAX_THREADS = 96; // banjo-nx: ReXGlue + Mesa run more threads than Unleashed
    constexpr uint64_t SAMPLE_INTERVAL_NS = 2'000'000;   // 500 samples per second per thread
    constexpr uint64_t REPORT_INTERVAL_NS = 30'000'000'000ull;
    constexpr uint32_t TABLE_SIZE = 1u << 17;            // (thread, 16-byte code line) -> samples
    // banjo-nx (as futari-nx): enough lines that a busy thread's tail is not cut off, each with its raw sample count, so
    // tools/switch-cpu-profile.py can add a function's lines up into its self time.
    constexpr uint32_t REPORT_LINES_PER_THREAD = 4000;
    constexpr uint32_t REPORT_MIN_SAMPLES = 50;         // threads that ran less are listed without lines

    // Samples taken while a thread sat in a system call (waits, sleeps, IPC): where it came from, as its
    // return address (LR) and the first return addresses found on its stack, so that a wait can be traced
    // to the code that waits (tools/switch-cpu-profile.py names them).
    constexpr uint32_t WAIT_TABLE_SIZE = 1u << 12;
    constexpr uint32_t WAIT_CALLERS = 8;                 // LR + 7 return addresses from the stack (round 12: was 4)
    constexpr uint32_t WAIT_STACK_BYTES = 4096;          // scanned above SP, while the thread is paused (was 1024)
    constexpr uint32_t REPORT_WAIT_LINES_PER_THREAD = 12;

    // Round 12, SwitchSlowFrameProfileMs: every sample of the game thread, running or waiting, with its callers, for the
    // last two seconds; the ones inside a frame whose work took at least the threshold go to their own tables.
    constexpr uint32_t FRAME_SAMPLES = 1024;
    constexpr uint32_t SLOW_FRAME_RECORDS = 64;
    constexpr uint32_t SLOW_TABLE_SIZE = 1u << 12;
    constexpr uint32_t REPORT_SLOW_LINES = 60;
    constexpr uint32_t REPORT_SLOW_STACKS = 40;

    struct ThreadSlot
    {
        Handle handle = 0;
        char name[48]{};
        bool active = false;
        uint64_t usageTicks = 0;    // CPU ticks at the previous AppendThreadCpuUsage
        uint64_t sampleTicks = 0;   // CPU ticks at the previous sample
        uint32_t samples = 0;       // samples taken while it had run since the previous one
        uint32_t idleSamples = 0;   // samples taken while it had not run
        uint32_t syscallSamples = 0;
        uint64_t coreTicks[4]{};    // CPU ticks on each core at the previous AppendThreadCpuUsage
    };

    struct Bucket
    {
        uint32_t key; // 0 = empty; otherwise ((slot << 26) | (offset >> 4)) + 1
        uint32_t count;
    };

    struct WaitBucket
    {
        uint32_t slot;
        uint32_t count;             // 0 = empty
        uint32_t callers[WAIT_CALLERS]; // module offsets (0 = none)
    };

    // A sample of the game thread for the slow-frame report: where it was (the code offset, or 0) and the return
    // addresses found on its stack (0 = none), and when.
    struct FrameSample
    {
        uint64_t tick;
        uint32_t chain[WAIT_CALLERS];
        uint32_t pc;
        bool running;
    };

    struct SlowFrameRecord
    {
        uint64_t start;
        uint64_t end;
    };

    struct StackBucket
    {
        uint32_t count;             // 0 = empty
        uint32_t chain[WAIT_CALLERS + 1]; // the code offset, then the callers
    };

    ThreadSlot g_slots[MAX_THREADS];
    Mutex g_slotsMutex;

    // SwitchSlowFrameProfileMs. The records are written by the game thread (Video::Present) and read by the sampler; the
    // samples and the tables only by the sampler, the tables under g_slotsMutex.
    std::atomic<uint64_t> g_slowThresholdTicks{ 0 };
    std::atomic<uint32_t> g_frameThread{ 0 };
    // Round 14: the thread registered as "main" (the game's main thread); only its frames are timed.
    std::atomic<uint32_t> g_mainThread{ 0 };
    uint64_t g_frameWorkStart = 0;
    std::atomic<uint32_t> g_frames{ 0 };
    SlowFrameRecord g_slowFrameRecords[SLOW_FRAME_RECORDS];
    std::atomic<uint32_t> g_slowFrameWrite{ 0 };
    uint32_t g_slowFrameRead = 0;
    // Port 1921: the sampler's tables (1.4 MB) are made by Start, for the sampler only; the sampler's thread is all that uses them.
    struct Tables
    {
        FrameSample frameSamples[FRAME_SAMPLES];
        Bucket slow[SLOW_TABLE_SIZE];
        StackBucket slowStacks[SLOW_TABLE_SIZE];
        Bucket table[TABLE_SIZE];
        WaitBucket wait[WAIT_TABLE_SIZE];
    };
    rex::TableAtNeed<Tables, 1> g_tables;
    uint64_t g_frameSamplesWritten = 0;
    uint32_t g_slowSamples = 0;
    uint32_t g_slowRunningSamples = 0;
    uint32_t g_slowFrames = 0;
    uint64_t g_slowFrameTicks = 0;
    uint64_t g_slowLongestTicks = 0;
    uint32_t g_slowDropped = 0;
    uint64_t g_usageWindowStart = 0;

    uint32_t g_tableDropped = 0;
    uint32_t g_waitDropped = 0;
    Thread g_samplerThread;
    bool g_samplerStarted = false;

    uint64_t ThreadTicks(Handle handle)
    {
        uint64_t ticks = 0;
        if (R_FAILED(svcGetInfo(&ticks, InfoType_ThreadTickCount, handle, UINT64_MAX)))
            return 0;
        return ticks;
    }

    uint64_t g_moduleBase = 0;
    uint64_t g_moduleSize = 0;

    void FindModule()
    {
        if (g_moduleBase != 0)
            return;

        g_moduleBase = reinterpret_cast<uint64_t>(&_start);

        // The size of the code mapping that holds it, for the report.
        MemoryInfo info{};
        u32 pageInfo = 0;
        if (R_SUCCEEDED(svcQueryMemory(&info, &pageInfo, g_moduleBase)))
            g_moduleSize = info.addr + info.size - g_moduleBase;
    }

    bool InModule(uint64_t address)
    {
        return address >= g_moduleBase && address - g_moduleBase < g_moduleSize;
    }

    uint32_t ReadCode(uint64_t address)
    {
        uint32_t instruction;
        memcpy(&instruction, reinterpret_cast<const void*>(address), sizeof(instruction));
        return instruction;
    }

    // A return address: inside the code and right after a BL or BLR.
    bool IsReturnAddress(uint64_t address)
    {
        if ((address & 3) != 0 || !InModule(address) || address - g_moduleBase < 4)
            return false;

        const uint32_t previous = ReadCode(address - 4);
        return (previous & 0xFC000000u) == 0x94000000u || (previous & 0xFFFFFC1Fu) == 0xD63F0000u;
    }

    // The thread is in a system call: Horizon reports a thread blocked in one with its PC at the SVC instruction
    // itself (round 9: the check only looked right after it, so no wait was ever attributed), and one stopped
    // on its way out right after it.
    bool InSystemCall(uint64_t pc)
    {
        if (!InModule(pc) || (pc & 3) != 0)
            return false;

        if ((ReadCode(pc) & 0xFFE0001Fu) == 0xD4000001u)
            return true;

        return pc - g_moduleBase >= 4 && (ReadCode(pc - 4) & 0xFFE0001Fu) == 0xD4000001u;
    }

    void AddSample(uint32_t slot, uint64_t pc)
    {
        const uint64_t base = g_moduleBase;
        if (pc < base || pc - base >= (uint64_t(1) << 30))
            return;

        const uint32_t key = ((slot << 26) | uint32_t((pc - base) >> 4)) + 1;
        uint32_t index = (key * 2654435761u) & (TABLE_SIZE - 1);
        for (uint32_t probe = 0; probe < 64; probe++)
        {
            Bucket& bucket = g_tables.Made()->table[(index + probe) & (TABLE_SIZE - 1)];
            if (bucket.key == key)
            {
                bucket.count++;
                return;
            }
            if (bucket.key == 0)
            {
                bucket.key = key;
                bucket.count = 1;
                return;
            }
        }

        g_tableDropped++;
    }

    void AddWaitSample(uint32_t slot, const uint32_t (&callers)[WAIT_CALLERS])
    {
        uint32_t hash = slot * 2654435761u;
        for (uint32_t caller : callers)
            hash = (hash ^ caller) * 2654435761u;

        for (uint32_t probe = 0; probe < 32; probe++)
        {
            WaitBucket& bucket = g_tables.Made()->wait[(hash + probe) & (WAIT_TABLE_SIZE - 1)];
            if (bucket.count != 0 && bucket.slot == slot && memcmp(bucket.callers, callers, sizeof(callers)) == 0)
            {
                bucket.count++;
                return;
            }
            if (bucket.count == 0)
            {
                bucket.slot = slot;
                bucket.count = 1;
                memcpy(bucket.callers, callers, sizeof(callers));
                return;
            }
        }

        g_waitDropped++;
    }

    // The return addresses on a paused thread's stack (and its LR first), up to `capacity`.
    uint32_t StackCallers(const ThreadContext& context, uint32_t* callers, uint32_t capacity, uint8_t* stackCopy)
    {
        uint32_t count = 0;
        if (IsReturnAddress(context.lr))
            callers[count++] = uint32_t(context.lr - g_moduleBase);

        MemoryInfo info{};
        u32 pageInfo = 0;
        const uint64_t sp = context.sp;
        if (count < capacity && R_SUCCEEDED(svcQueryMemory(&info, &pageInfo, sp)) && info.type != MemType_Unmapped &&
            (info.perm & Perm_R) != 0)
        {
            const uint64_t end = std::min<uint64_t>(info.addr + info.size, sp + WAIT_STACK_BYTES);
            if (end > sp)
            {
                memcpy(stackCopy, reinterpret_cast<const void*>(sp), size_t(end - sp));
                for (uint64_t offset = 0; offset + 8 <= end - sp && count < capacity; offset += 8)
                {
                    uint64_t value;
                    memcpy(&value, stackCopy + offset, sizeof(value));
                    if (IsReturnAddress(value) && uint32_t(value - g_moduleBase) != callers[count ? count - 1 : 0])
                        callers[count++] = uint32_t(value - g_moduleBase);
                }
            }
        }

        return count;
    }

    void AddSlowSample(const FrameSample& sample)
    {
        // Its code line, as a pseudo-thread of slot 0 (the table holds only this thread).
        if (sample.pc != 0)
        {
            const uint32_t key = (sample.pc >> 4) + 1;
            uint32_t index = (key * 2654435761u) & (SLOW_TABLE_SIZE - 1);
            bool added = false;
            for (uint32_t probe = 0; probe < 64 && !added; probe++)
            {
                Bucket& bucket = g_tables.Made()->slow[(index + probe) & (SLOW_TABLE_SIZE - 1)];
                if (bucket.key == key || bucket.key == 0)
                {
                    bucket.key = key;
                    bucket.count++;
                    added = true;
                }
            }
            g_slowDropped += !added;
        }

        // Its call chain: the code offset, then the callers.
        uint32_t chain[WAIT_CALLERS + 1]{};
        chain[0] = sample.pc;
        memcpy(chain + 1, sample.chain, sizeof(sample.chain));
        uint32_t hash = 0;
        for (uint32_t value : chain)
            hash = (hash ^ value) * 2654435761u;
        for (uint32_t probe = 0; probe < 32; probe++)
        {
            StackBucket& bucket = g_tables.Made()->slowStacks[(hash + probe) & (SLOW_TABLE_SIZE - 1)];
            if (bucket.count != 0 && memcmp(bucket.chain, chain, sizeof(chain)) == 0)
            {
                bucket.count++;
                break;
            }
            if (bucket.count == 0)
            {
                bucket.count = 1;
                memcpy(bucket.chain, chain, sizeof(chain));
                break;
            }
        }

        g_slowSamples++;
        g_slowRunningSamples += sample.running;
    }

    // The slow frames whose samples have all been taken (the newest sample is past their end): their samples go to the
    // tables. Under g_slotsMutex.
    void ProcessSlowFrames()
    {
        if (g_frameSamplesWritten == 0)
            return;

        const uint64_t newest = g_tables.Made()->frameSamples[(g_frameSamplesWritten - 1) % FRAME_SAMPLES].tick;
        const uint32_t written = g_slowFrameWrite.load(std::memory_order_acquire);
        if (written - g_slowFrameRead > SLOW_FRAME_RECORDS)
            g_slowFrameRead = written - SLOW_FRAME_RECORDS;

        while (g_slowFrameRead != written)
        {
            const SlowFrameRecord record = g_slowFrameRecords[g_slowFrameRead % SLOW_FRAME_RECORDS];
            if (record.end > newest)
                break;

            const uint64_t available = std::min<uint64_t>(g_frameSamplesWritten, FRAME_SAMPLES);
            for (uint64_t i = g_frameSamplesWritten - available; i < g_frameSamplesWritten; i++)
            {
                const FrameSample& sample = g_tables.Made()->frameSamples[i % FRAME_SAMPLES];
                if (sample.tick >= record.start && sample.tick < record.end)
                    AddSlowSample(sample);
            }

            const uint64_t ticks = record.end - record.start;
            g_slowFrames++;
            g_slowFrameTicks += ticks;
            g_slowLongestTicks = std::max(g_slowLongestTicks, ticks);
            g_slowFrameRead++;
        }
    }

    // Report data copied out of the tables under the lock; formatted and written without it.
    struct ReportThread
    {
        uint32_t slot;
        char name[48];
        uint32_t samples;
        uint32_t idleSamples;
        uint32_t syscallSamples;
    };

    struct ReportSlowFrames
    {
        uint32_t frames;            // all frames of the window
        uint32_t slowFrames;
        uint64_t slowTicks;
        uint64_t longestTicks;
        uint32_t samples;
        uint32_t running;
        std::vector<Bucket> lines;
        std::vector<StackBucket> stacks;
    };

    // Port 1508: a call chain's line (nine callers of twelve characters at most: far from the end of any buffer).
    void AppendStack(std::string& report, double percent, const uint32_t* callers, uint32_t count)
    {
        os::switch_cpu_profiler::Append(report, "      %5.1f%%  wait", percent);
        for (uint32_t i = 0; i < count; i++)
        {
            if (callers[i] != 0)
                os::switch_cpu_profiler::Append(report, " +0x%07x", callers[i]);
        }
        report += '\n';
    }

    [[gnu::cold]] void FormatReport(std::string& report, uint64_t windowTicks, const std::vector<ReportThread>& threads,
        std::vector<Bucket>& buckets, std::vector<WaitBucket>& waits, uint32_t dropped, uint32_t waitDropped,
        ReportSlowFrames& slow)
    {
        report.reserve(65536);

        os::switch_cpu_profiler::Append(report, "[cpu profile] %.1f s, module base 0x%llx (code 0x%llx bytes), %u samples dropped; "
            "run tools/switch-cpu-profile.py on this log to name the addresses\n",
            double(windowTicks) / double(armGetSystemTickFreq()), (unsigned long long)g_moduleBase,
            (unsigned long long)g_moduleSize, dropped);

        rex::ColdSort(buckets.begin(), buckets.end(), [](const Bucket& a, const Bucket& b)
            {
                const uint32_t slotA = (a.key - 1) >> 26;
                const uint32_t slotB = (b.key - 1) >> 26;
                return slotA != slotB ? slotA < slotB : a.count > b.count;
            });

        rex::ColdSort(waits.begin(), waits.end(), [](const WaitBucket& a, const WaitBucket& b)
            {
                return a.slot != b.slot ? a.slot < b.slot : a.count > b.count;
            });

        for (const ReportThread& thread : threads)
        {
            os::switch_cpu_profiler::Append(report, "  thread %s: %u samples while running, %u while waiting\n",
                thread.name, thread.samples, thread.idleSamples);

            if (thread.samples >= REPORT_MIN_SAMPLES)
            {
                uint32_t shown = 0;
                for (const Bucket& bucket : buckets)
                {
                    if (((bucket.key - 1) >> 26) != thread.slot || shown++ == REPORT_LINES_PER_THREAD)
                        continue;

                    os::switch_cpu_profiler::Append(report, "    %6.3f%%  +0x%07x x%u\n", 100.0 * bucket.count / thread.samples,
                        ((bucket.key - 1) & ((1u << 26) - 1)) << 4, bucket.count);
                }
            }

            // Where its system calls (waits, sleeps, IPC) came from.
            if (thread.syscallSamples >= REPORT_MIN_SAMPLES / 5)
            {
                os::switch_cpu_profiler::Append(report, "    system calls in %u samples; from (return address, then stack):\n",
                    thread.syscallSamples);

                uint32_t shown = 0;
                for (const WaitBucket& wait : waits)
                {
                    if (wait.slot != thread.slot || shown++ == REPORT_WAIT_LINES_PER_THREAD)
                        continue;

                    AppendStack(report, 100.0 * wait.count / thread.syscallSamples, wait.callers, WAIT_CALLERS);
                }
            }
        }

        if (waitDropped != 0)
        {
            os::switch_cpu_profiler::Append(report, "  %u system call samples dropped (table full)\n", waitDropped);
        }

        const uint64_t threshold = g_slowThresholdTicks.load(std::memory_order_relaxed);
        if (threshold != 0)
        {
            const double tickMs = 1000.0 / double(armGetSystemTickFreq());
            os::switch_cpu_profiler::Append(report, "  slow frames: %u of %u frames with at least %.0f ms of game-thread work (longest %.1f ms, "
                "%.0f ms in all); every sample of the game thread in them, running or waiting, and the callers on its stack:\n",
                slow.slowFrames, slow.frames, double(threshold) * tickMs, double(slow.longestTicks) * tickMs,
                double(slow.slowTicks) * tickMs);

            if (slow.samples != 0)
            {
                // In the format of a thread, so that tools/switch-cpu-profile.py names it (its "system calls" are every
                // sample here: the call chains of all of them).
                os::switch_cpu_profiler::Append(report, "  thread main in slow frames: %u samples while running, 0 while waiting\n", slow.samples);

                rex::ColdSort(slow.lines.begin(), slow.lines.end(), [](const Bucket& a, const Bucket& b) { return a.count > b.count; });
                uint32_t shown = 0;
                for (const Bucket& bucket : slow.lines)
                {
                    if (shown++ == REPORT_SLOW_LINES)
                        break;
                    os::switch_cpu_profiler::Append(report, "    %6.3f%%  +0x%07x\n", 100.0 * bucket.count / slow.samples, (bucket.key - 1) << 4);
                }

                os::switch_cpu_profiler::Append(report, "    system calls in %u samples; from (return address, then stack):\n", slow.samples);
                rex::ColdSort(slow.stacks.begin(), slow.stacks.end(), [](const StackBucket& a, const StackBucket& b) { return a.count > b.count; });
                shown = 0;
                for (const StackBucket& bucket : slow.stacks)
                {
                    if (shown++ == REPORT_SLOW_STACKS)
                        break;
                    AppendStack(report, 100.0 * bucket.count / slow.samples, bucket.chain, WAIT_CALLERS + 1);
                }
            }
        }
    }

    void SamplerThread(void*)
    {
        const Handle self = threadGetCurHandle();
        uint64_t reportStart = armGetSystemTick();
        const uint64_t reportTicks = armNsToTicks(REPORT_INTERVAL_NS);

        std::vector<ReportThread> reportThreads;
        std::vector<Bucket> reportBuckets;
        std::vector<WaitBucket> reportWaits;
        ReportSlowFrames reportSlow;
        static uint8_t stackCopy[WAIT_STACK_BYTES];

        while (true)
        {
            svcSleepThread(SAMPLE_INTERVAL_NS);

            mutexLock(&g_slotsMutex);
            for (uint32_t slot = 0; slot < MAX_THREADS; slot++)
            {
                ThreadSlot& thread = g_slots[slot];
                if (!thread.active || thread.handle == self)
                    continue;

                // A thread that has not run since the last sample is waiting: its position is where it
                // blocked, which says nothing about where CPU time goes. (The game thread, with the slow-frame
                // report on, is still captured: where it waits is what a slow frame is made of.)
                const bool frameThread = thread.handle == g_frameThread.load(std::memory_order_relaxed) &&
                    g_slowThresholdTicks.load(std::memory_order_relaxed) != 0;
                const uint64_t ticks = ThreadTicks(thread.handle);
                const bool ran = ticks != thread.sampleTicks;
                if (!ran)
                {
                    thread.idleSamples++;
                    if (!frameThread)
                        continue;
                }
                thread.sampleTicks = ticks;

                // Nothing between pause and resume may allocate, lock or log: the paused thread may hold
                // any of those locks. Its stack is only read while it is paused (it cannot exit meanwhile).
                if (R_FAILED(svcSetThreadActivity(thread.handle, ThreadActivity_Paused)))
                    continue;

                ThreadContext context;
                const Result result = svcGetThreadContext3(&context, thread.handle);

                bool inSystemCall = false;
                uint32_t callers[WAIT_CALLERS]{};
                if (R_SUCCEEDED(result) && (InSystemCall(context.pc.x) || frameThread))
                {
                    inSystemCall = InSystemCall(context.pc.x);
                    StackCallers(context, callers, WAIT_CALLERS, stackCopy);
                }

                svcSetThreadActivity(thread.handle, ThreadActivity_Runnable);

                if (R_SUCCEEDED(result))
                {
                    if (frameThread)
                    {
                        FrameSample& sample = g_tables.Made()->frameSamples[g_frameSamplesWritten++ % FRAME_SAMPLES];
                        sample.tick = armGetSystemTick();
                        sample.pc = InModule(context.pc.x) ? uint32_t(context.pc.x - g_moduleBase) : 0;
                        memcpy(sample.chain, callers, sizeof(callers));
                        sample.running = ran;
                    }

                    if (ran)
                    {
                        AddSample(slot, context.pc.x);
                        thread.samples++;
                        if (inSystemCall)
                        {
                            AddWaitSample(slot, callers);
                            thread.syscallSamples++;
                        }
                    }
                }
            }
            ProcessSlowFrames();
            mutexUnlock(&g_slotsMutex);

            const uint64_t now = armGetSystemTick();
            if (now - reportStart >= reportTicks)
            {
                // Copy and reset under the lock; format and write without it.
                reportThreads.clear();
                reportBuckets.clear();
                reportWaits.clear();

                mutexLock(&g_slotsMutex);
                for (uint32_t slot = 0; slot < MAX_THREADS; slot++)
                {
                    ThreadSlot& thread = g_slots[slot];
                    if (thread.samples != 0)
                    {
                        ReportThread copy{};
                        copy.slot = slot;
                        memcpy(copy.name, thread.name, sizeof(copy.name));
                        copy.samples = thread.samples;
                        copy.idleSamples = thread.idleSamples;
                        copy.syscallSamples = thread.syscallSamples;
                        reportThreads.push_back(copy);
                    }

                    thread.samples = 0;
                    thread.idleSamples = 0;
                    thread.syscallSamples = 0;
                }

                for (Bucket& bucket : g_tables.Made()->table)
                {
                    if (bucket.key != 0)
                        reportBuckets.push_back(bucket);
                }
                for (WaitBucket& wait : g_tables.Made()->wait)
                {
                    if (wait.count != 0)
                        reportWaits.push_back(wait);
                }

                const uint32_t dropped = g_tableDropped;
                const uint32_t waitDropped = g_waitDropped;
                memset(g_tables.Made()->table, 0, sizeof(Tables::table));
                memset(g_tables.Made()->wait, 0, sizeof(Tables::wait));
                g_tableDropped = 0;
                g_waitDropped = 0;

                reportSlow.lines.clear();
                reportSlow.stacks.clear();
                for (const Bucket& bucket : g_tables.Made()->slow)
                {
                    if (bucket.key != 0)
                        reportSlow.lines.push_back(bucket);
                }
                for (const StackBucket& bucket : g_tables.Made()->slowStacks)
                {
                    if (bucket.count != 0)
                        reportSlow.stacks.push_back(bucket);
                }
                reportSlow.frames = g_frames.exchange(0, std::memory_order_relaxed);
                reportSlow.slowFrames = g_slowFrames;
                reportSlow.slowTicks = g_slowFrameTicks;
                reportSlow.longestTicks = g_slowLongestTicks;
                reportSlow.samples = g_slowSamples;
                reportSlow.running = g_slowRunningSamples;
                memset(g_tables.Made()->slow, 0, sizeof(Tables::slow));
                memset(g_tables.Made()->slowStacks, 0, sizeof(Tables::slowStacks));
                g_slowFrames = 0;
                g_slowFrameTicks = 0;
                g_slowLongestTicks = 0;
                g_slowSamples = 0;
                g_slowRunningSamples = 0;
                mutexUnlock(&g_slotsMutex);

                std::string report;
                FormatReport(report, now - reportStart, reportThreads, reportBuckets, reportWaits, dropped, waitDropped,
                    reportSlow);
                os::switch_cpu_profiler::WriteLog(report);

                reportStart = armGetSystemTick();
            }
        }
    }

    int FindSlot(Handle handle)
    {
        for (int i = 0; i < MAX_THREADS; i++)
        {
            if (g_slots[i].active && g_slots[i].handle == handle)
                return i;
        }
        return -1;
    }

    struct MutexInitializer
    {
        MutexInitializer() { mutexInit(&g_slotsMutex); }
    } g_mutexInitializer;
}

void os::switch_cpu_profiler::RegisterCurrentThread(const char* name)
{
    RegisterThread(threadGetCurHandle(), name);
}

// banjo-nx: threads are registered from the SDK's threadCreate / pthread_setname_np wrappers
// (sdk/src/ui/switch_perf.cpp), so every ReXGlue, guest and Mesa thread is covered without
// touching each thread's entry point. A second call for the same handle only renames it.
void os::switch_cpu_profiler::RegisterThread(uint32_t handle, const char* name)
{
    if (handle == 0 || name == nullptr)
        return;

    mutexLock(&g_slotsMutex);
    int slot = FindSlot(handle);
    if (slot < 0)
    {
        for (int i = 0; i < MAX_THREADS; i++)
        {
            if (!g_slots[i].active && g_slots[i].samples == 0)
            {
                slot = i;
                break;
            }
        }
    }

    if (slot >= 0)
    {
        ThreadSlot& thread = g_slots[slot];
        thread.handle = handle;
        snprintf(thread.name, sizeof(thread.name), "%s", name);
        if (strcmp(name, "main") == 0)
            g_mainThread.store(handle, std::memory_order_relaxed);
        thread.usageTicks = ThreadTicks(handle);
        thread.sampleTicks = thread.usageTicks;
        thread.active = true;
    }
    mutexUnlock(&g_slotsMutex);
}

void os::switch_cpu_profiler::RegisterCurrentThreadWithAddress(const char* prefix, uint32_t guestAddress)
{
    // Kept per thread: the slot copies it anyway.
    char name[48];
    snprintf(name, sizeof(name), "%s %08X", prefix, guestAddress);
    RegisterCurrentThread(name);
}

void os::switch_cpu_profiler::UnregisterCurrentThread()
{
    UnregisterThread(threadGetCurHandle());
}

void os::switch_cpu_profiler::UnregisterThread(uint32_t handle)
{
    mutexLock(&g_slotsMutex);
    const int slot = FindSlot(handle);
    if (slot >= 0)
        g_slots[slot].active = false; // Its samples, if any, are still reported once.
    mutexUnlock(&g_slotsMutex);
}

void os::switch_cpu_profiler::Start(bool sampler)
{
    g_usageWindowStart = armGetSystemTick();
    FindModule();

    if (!sampler || g_samplerStarted)
        return;
    if (!g_tables.Get()) // port 1921
    {
        os::switch_cpu_profiler::WriteLogF("CPU profiler: no memory for its tables (%llu KB): no sampling\n",
            (unsigned long long)(sizeof(Tables) >> 10));
        return;
    }

    // Above every thread it samples (the audio pump is 0x20), so a sample is never late behind them.
    if (R_SUCCEEDED(threadCreate(&g_samplerThread, SamplerThread, nullptr, nullptr, 0x10000, 0x1E, -2)))
    {
        UnregisterThread(g_samplerThread.handle); // banjo-nx: the threadCreate wrapper registered it; never sample itself
        svcSetThreadCoreMask(g_samplerThread.handle, -1, 0x7);
        if (R_SUCCEEDED(threadStart(&g_samplerThread)))
        {
            g_samplerStarted = true;
            os::switch_cpu_profiler::WriteLogF("CPU profiler: sampling registered threads every %llu us, report every %llu s\n",
                (unsigned long long)(SAMPLE_INTERVAL_NS / 1000), (unsigned long long)(REPORT_INTERVAL_NS / 1000000000ull));
        }
    }
}

void os::switch_cpu_profiler::SetSlowFrameThreshold(uint32_t milliseconds)
{
    g_slowThresholdTicks.store(milliseconds == 0 ? 0 : armNsToTicks(uint64_t(milliseconds) * 1000000ull), std::memory_order_relaxed);
}

void os::switch_cpu_profiler::FrameWorkEnd()
{
    const uint64_t threshold = g_slowThresholdTicks.load(std::memory_order_relaxed);
    if (threshold == 0)
        return;

    // Round 13: the thread presenting now, every time. Round 12 kept the first one, a guest thread that presents
    // the boot screens, so the game thread itself was never sampled as the frame thread and no slow frame was
    // ever reported ("0 of 1162 frames" in windows averaging 27 ms of work).
    const Handle current = threadGetCurHandle();

    // Round 14: the loading screens are presented by a loader thread (entry 82DF'A2B8), whose "frames" are mostly sleeps
    // between file reads; round 13's report counted them as the game thread's (30% of its slow-frame samples were
    // that thread's nanosleep). Only the main thread's frames are timed now, so the report is the game thread's.
    const uint32_t mainThread = g_mainThread.load(std::memory_order_relaxed);
    if (mainThread != 0 && current != mainThread)
    {
        g_frameWorkStart = 0;
        return;
    }

    if (g_frameThread.load(std::memory_order_relaxed) != current)
        g_frameThread.store(current, std::memory_order_relaxed);

    g_frames.fetch_add(1, std::memory_order_relaxed);
    const uint64_t now = armGetSystemTick();
    if (g_frameWorkStart != 0 && now - g_frameWorkStart >= threshold)
    {
        const uint32_t index = g_slowFrameWrite.load(std::memory_order_relaxed);
        g_slowFrameRecords[index % SLOW_FRAME_RECORDS] = { g_frameWorkStart, now };
        g_slowFrameWrite.store(index + 1, std::memory_order_release);
    }
}

void os::switch_cpu_profiler::FrameWorkStart()
{
    if (g_slowThresholdTicks.load(std::memory_order_relaxed) == 0)
        return;

    const uint32_t mainThread = g_mainThread.load(std::memory_order_relaxed);
    if (mainThread == 0 || threadGetCurHandle() == mainThread)
        g_frameWorkStart = armGetSystemTick();
}

void os::switch_cpu_profiler::AppendThreadCpuUsage(std::string& out)
{
    // Called from the game's main thread: never wait for the sampler.
    if (!mutexTryLock(&g_slotsMutex))
        return;

    const uint64_t now = armGetSystemTick();
    const uint64_t window = now - g_usageWindowStart;
    g_usageWindowStart = now;
    if (window == 0)
    {
        mutexUnlock(&g_slotsMutex);
        return;
    }

    for (ThreadSlot& thread : g_slots)
    {
        if (!thread.active)
            continue;

        const uint64_t ticks = ThreadTicks(thread.handle);
        const uint64_t used = ticks - thread.usageTicks;
        thread.usageTicks = ticks;

        // Round 12: its time on each core (the kernel counts it per core too).
        // Round 13: a core's count can read lower than the time before (round 12 printed the wrapped difference,
        // "c1 14924679665271"), so a negative step counts as nothing, and the split is only printed when it adds
        // up to the thread's total.
        double corePercent[4]{};
        double coreSum = 0.0;
        for (uint32_t core = 0; core < 4; core++)
        {
            uint64_t coreTicks = 0;
            if (R_FAILED(svcGetInfo(&coreTicks, InfoType_ThreadTickCount, thread.handle, core)))
                coreTicks = thread.coreTicks[core];
            const uint64_t step = coreTicks >= thread.coreTicks[core] ? coreTicks - thread.coreTicks[core] : 0;
            corePercent[core] = 100.0 * double(step) / double(window);
            coreSum += corePercent[core];
            thread.coreTicks[core] = coreTicks;
        }

        // Only threads that did something worth a look.
        const double percent = 100.0 * double(used) / double(window);
        if (percent < 0.5)
            continue;

        Append(out, "%s%s %.1f%%", out.empty() || out.back() == ' ' ? "" : ", ", thread.name, percent);
        if (percent >= 5.0 && std::abs(coreSum - percent) <= std::max(2.0, percent * 0.1))
        {
            int length = 0;
            char cores[64];
            for (uint32_t core = 0; core < 4; core++)
            {
                if (corePercent[core] >= 1.0 && length >= 0 && size_t(length) < sizeof(cores) - 12)
                    length += snprintf(cores + length, sizeof(cores) - length, "%sc%u %.0f", length == 0 ? " (" : ", ", core, corePercent[core]);
            }
            if (length > 0)
            {
                out += cores;
                out += ')';
            }
        }
    }
    mutexUnlock(&g_slotsMutex);
}

uint64_t os::switch_cpu_profiler::TotalThreadTicks()
{
    uint64_t total = 0;
    mutexLock(&g_slotsMutex);
    for (const ThreadSlot& thread : g_slots)
    {
        if (thread.active)
            total += ThreadTicks(thread.handle);
    }
    mutexUnlock(&g_slotsMutex);
    return total;
}

uint64_t os::switch_cpu_profiler::CurrentThreadTicks()
{
    return ThreadTicks(threadGetCurHandle());
}

uint32_t os::switch_cpu_profiler::CurrentThreadHandle()
{
    return threadGetCurHandle();
}

uint64_t os::switch_cpu_profiler::ThreadTicksOfHandle(uint32_t handle)
{
    return handle ? ThreadTicks(handle) : 0;
}

size_t os::switch_cpu_profiler::CopyThreads(ThreadInfo* out, size_t capacity)
{
    size_t count = 0;
    mutexLock(&g_slotsMutex);
    for (const ThreadSlot& thread : g_slots)
    {
        if (!thread.active || count == capacity)
            continue;

        out[count].handle = thread.handle;
        memcpy(out[count].name, thread.name, sizeof(out[count].name));
        count++;
    }
    mutexUnlock(&g_slotsMutex);
    return count;
}

bool os::switch_cpu_profiler::TryGetCurrentThreadName(char* out, size_t size)
{
    if (size == 0 || !mutexTryLock(&g_slotsMutex))
        return false;

    const Handle handle = threadGetCurHandle();
    bool found = false;
    for (const ThreadSlot& thread : g_slots)
    {
        if (thread.active && thread.handle == handle)
        {
            snprintf(out, size, "%s", thread.name);
            found = true;
            break;
        }
    }

    mutexUnlock(&g_slotsMutex);
    return found;
}

uint64_t os::switch_cpu_profiler::ModuleBase()
{
    return g_moduleBase;
}

uint64_t os::switch_cpu_profiler::ModuleSize()
{
    return g_moduleSize;
}

// banjo-nx: Unleashed writes to stderr.log; here the reports get a file of their own in the SDK's log
// folder (<NRO folder>/logs/rex/banjo_profiler.log), opened once and written in one call per report.
extern "C" const char* RexSwitchLogDir(void);

void os::switch_cpu_profiler::WriteLog(const char* text, size_t size)
{
    static Mutex mutex;
    static FILE* file = nullptr;
    static bool tried = false;

    mutexLock(&mutex);
    if (!tried)
    {
        tried = true;
        std::string path = RexSwitchLogDir();
        path += "banjo_profiler.log";
        file = fopen(path.c_str(), "a");
    }
    if (file != nullptr)
    {
        fwrite(text, 1, size, file);
        fflush(file);
    }
    mutexUnlock(&mutex);
}

void os::switch_cpu_profiler::Append(std::string& out, const char* format, ...)
{
    char piece[384];
    va_list args;
    va_start(args, format);
    if (vsnprintf(piece, sizeof(piece), format, args) > 0)
        out += piece;
    va_end(args);
}

void os::switch_cpu_profiler::WriteLogF(const char* format, ...)
{
    char line[512];
    va_list args;
    va_start(args, format);
    const int length = vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    if (length > 0)
        WriteLog(line, std::min(size_t(length), sizeof(line) - 1));
}
