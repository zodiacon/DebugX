// Kernel processes and threads, on the local kernel (needs an elevated runner and a system booted with /debug: skipped
// otherwise). The process looked at is the runner's own: what is seen of it can be checked from the inside.
#include "Harness.h"
#include <atlstr.h>
#include "DebugX.Kernel.h"

using namespace DebugEngine;
using namespace DebugX::Analysis;

// what the debugger reads of this process's memory, through the kernel
static volatile ULONG64 g_Marker = 0x0DEB06E7E5715ULL;

namespace {
	struct KernelThread {
		ULONG64 Address;
		ULONG Tid;
		ULONG64 Start;
	};
}

// Without the kernel's symbols -- a kernel over a connection before they have come -- the walks of the lists end at once.
// They used to go round the list for ever, looking for a head that had not been found, and filled the memory. A user-mode
// target has no nt module: the same as far as the walks are concerned, and it needs no kernel.
static Task<void> WithoutKernelSymbols(DebuggerX& dbg) {
	auto hr = co_await dbg.LaunchAndAttach(Target(L"loop").c_str());
	Check(SUCCEEDED(hr), "launch loop.exe (no kernel symbols)");
	if (FAILED(hr))
		co_return;

	bool valid = true, complete = false, processes = true, threads = true;
	auto start = ::GetTickCount64();
	co_await dbg.RunAsync([&](IDebugClient* client) -> HRESULT {
		KernelProcessEnumerator enumerator(client);
		valid = enumerator.IsValid();
		processes = enumerator.GetNextProcess() != nullptr;
		complete = enumerator.IsComplete();
		// (any address: there are no _EPROCESS and _ETHREAD types to find the list with)
		KernelProcessThreadEnumerator tenum(0xFFFF800000001000ull, client);
		threads = tenum.GetNextThread() != nullptr;
		return S_OK;
		});
	Check(!valid, "no kernel symbols: the process list is not valid");
	Check(!processes && complete, "no kernel symbols: no processes, and nothing left out");
	Check(!threads, "no kernel symbols: no threads");
	Check(::GetTickCount64() - start < 10000, "no kernel symbols: the walks end at once");
	co_await dbg.Stop();
}

Task<void> KernelSuite(DebuggerX& dbg) {
	co_await WithoutKernelSymbols(dbg);

	auto hr = co_await dbg.AttachLocalKernel();
	if (FAILED(hr)) {
		printf("SKIP: the local kernel cannot be attached to (0x%08X): an elevated runner and bcdedit /debug on are needed\n", hr);
		::PostQuitMessage(0);
		co_return;
	}
	Check(dbg.GetTargetType() == TargetType::LocalKernel, "attached to the local kernel");

	// the kernel's symbols (its types: EPROCESS, ETHREAD) come from Microsoft's symbol server, if no path says otherwise
	std::wstring symbolPath, sourcePath;
	co_await dbg.GetSymbolPaths(symbolPath, sourcePath);
	if (symbolPath.empty()) {
		std::wstring cache = L"C:\\Symbols";
		if (::GetFileAttributesW(cache.c_str()) == INVALID_FILE_ATTRIBUTES) {
			wchar_t temp[MAX_PATH];
			::GetTempPathW(_countof(temp), temp);
			cache = std::wstring(temp) + L"DebugEngineTests.Symbols";
		}
		co_await dbg.SetSymbolPath((L"srv*" + cache + L"*https://msdl.microsoft.com/download/symbols").c_str());
		co_await dbg.ReloadSymbols();
	}
	// (a symbol server needs symsrv.dll next to the engine's dbghelp.dll: without it only a symbol path of plain folders
	// with the kernel's PDB in them works)
	if (co_await Eval(dbg, L"nt!PsActiveProcessHead") == ~0ull) {
		printf("SKIP: no symbols for the kernel (no symsrv.dll next to the engine's dbghelp.dll, or not on the symbol path)\n");
		co_await dbg.Detach();
		::PostQuitMessage(0);
		co_return;
	}

	// a thread that waits for the whole suite: a local kernel can give the registers of a thread that waits, not of one
	// that runs on a processor at the time (this one could: "Unable to get context for thread running on processor N")
	auto parkedEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
	DWORD parkedTid = 0;
	auto parked = ::CreateThread(nullptr, 0, [](void* e) -> DWORD {
		::WaitForSingleObject(static_cast<HANDLE>(e), INFINITE);
		return 0;
		}, parkedEvent, 0, &parkedTid);
	::Sleep(100);

	// this process's EPROCESS, and its threads
	ULONG64 self = 0;
	std::vector<KernelThread> threads;
	const auto pid = ::GetCurrentProcessId();
	hr = co_await dbg.RunAsync([&](IDebugClient* client) -> HRESULT {
		KernelProcessEnumerator processes(client);
		while (auto p = processes.GetNextProcess()) {
			if (p->GetProcessId() != pid)
				continue;
			self = p->GetProcessAddress();
			auto enumerator = p->GetThreadEnumerator();
			while (auto t = enumerator->GetNextThread())
				threads.push_back({ t->GetAddress(), t->GetClientId().ThreadId, t->GetStartAddress() });
			break;
		}
		return self ? S_OK : E_FAIL;
		});
	Check(SUCCEEDED(hr) && self != 0, "this process found among the kernel's (EPROCESS)");

	if (::GetEnvironmentVariableW(L"DEBUGENGINETESTS_PROFILE", nullptr, 0)) {
		co_await dbg.RunAsync([&](IDebugClient* client) -> HRESULT {
			LARGE_INTEGER freq, t0, t1;
			::QueryPerformanceFrequency(&freq);
			double ms[10]{};
			int count = 0;
			KernelProcessEnumerator processes(client);
			auto time = [&](int i, auto&& f) { ::QueryPerformanceCounter(&t0); f(); ::QueryPerformanceCounter(&t1); ms[i] += (t1.QuadPart - t0.QuadPart) * 1000.0 / freq.QuadPart; };
			while (true) {
				KernelProcessAnalyzer* p = nullptr;
				time(0, [&] { p = processes.GetNextProcess(); });
				if (!p || ++count > 2000)
					break;
				time(1, [&] { p->GetProcessId(); });
				time(2, [&] { p->GetImageName(); });
				time(3, [&] { p->GetThreadCount(); });
				time(4, [&] { p->GetCreateTime(); p->GetExitTime(); });
				time(5, [&] { p->GetSessionId(); });
				time(6, [&] { p->GetDirectoryTableBase(); });
				time(7, [&] { p->GetPeb(); });
			}
			const char* names[] = { "next", "pid", "image", "threads", "times", "session", "dirbase", "peb" };
			printf("  %d processes; ms in all:", count);
			for (int i = 0; i < 8; i++)
				printf(" %s %.0f", names[i], ms[i]);
			printf("\n");
			return S_OK;
			});
	}
	printf("  EPROCESS 0x%llX, %zu threads\n", self, threads.size());
	Check(std::any_of(threads.begin(), threads.end(), [](auto& t) { return t.Tid == ::GetCurrentThreadId(); }), "its threads include this one");
	Check(std::all_of(threads.begin(), threads.end(), [](auto& t) { return t.Start != 0; }), "every thread has a start address");

	// .process /p /r: its memory and its modules. (On the local kernel the process looked at is the debugger's own at first
	// -- this one: the System process is gone to first.)
	auto system = co_await Eval(dbg, L"poi(nt!PsInitialSystemProcess)");
	hr = co_await dbg.SetKernelProcess(system);
	ULONG64 now = 0;
	co_await dbg.GetKernelProcess(now);
	Check(SUCCEEDED(hr) && now == system && system != self, "SetKernelProcess: the System process");
	hr = co_await dbg.SetKernelProcess(self);
	Check(SUCCEEDED(hr), "SetKernelProcess: this one");
	co_await dbg.GetKernelProcess(now);
	Check(now == self, "GetKernelProcess: this process now");
	std::vector<BYTE> bytes;
	co_await dbg.ReadMemory(reinterpret_cast<ULONG64>(&g_Marker), bytes, sizeof(g_Marker));
	Check(bytes.size() == sizeof(g_Marker) && *reinterpret_cast<ULONG64*>(bytes.data()) == g_Marker, "its user-mode memory reads as it is");
	std::vector<ModuleInfo> modules;
	co_await dbg.EnumModules(modules);
	Check(std::any_of(modules.begin(), modules.end(), [](auto& m) { return _wcsicmp(m.Name.c_str(), L"DebugEngineTests") == 0; }),
		"its user-mode modules are listed");

	hr = co_await dbg.SetKernelProcess(self, true);
	Check(hr == E_NOTIMPL, "invasive (.process /i) is for a kernel over a connection only");

	// .thread /p /r: the thread the debugger looks at (one that waits: see above)
	auto waiting = std::find_if(threads.begin(), threads.end(), [&](auto& t) { return t.Tid == parkedTid; });
	Check(waiting != threads.end(), "the waiting thread is among them");
	if (waiting != threads.end()) {
		hr = co_await dbg.SetKernelThread(waiting->Address);
		Check(SUCCEEDED(hr), "SetKernelThread: a thread that waits");
		Check(co_await Eval(dbg, L"@$thread") == waiting->Address, "@$thread is it");
	}

	// the object manager's namespace, the drivers, and the IRP of a read that waits (a thread of this process, on a pipe)
	HANDLE pipeRead = nullptr, pipeWrite = nullptr;
	::CreatePipe(&pipeRead, &pipeWrite, nullptr, 0);
	DWORD readerTid = 0;
	auto reader = ::CreateThread(nullptr, 0, [](void* p) -> DWORD {
		char buffer[8];
		DWORD read;
		::ReadFile(static_cast<HANDLE>(p), buffer, sizeof(buffer), &read, nullptr);
		return 0;
		}, pipeRead, 0, &readerTid);
	::Sleep(200);
	std::vector<KernelObject> root;
	std::vector<KernelDriver> drivers;
	std::vector<KernelIrp> irps;
	CString dosDevices;
	co_await dbg.RunAsync([&](IDebugClient* client) -> HRESULT {
		KernelObjectAnalyzer objects(client);
		root = objects.EnumDirectory(objects.GetRootDirectory());
		drivers = objects.EnumDrivers();
		if (auto link = objects.FindObject(L"\\DosDevices"))
			dosDevices = objects.GetSymbolicLinkTarget(link);
		KernelProcessEnumerator processes(client);
		while (auto p = processes.GetNextProcess()) {
			if (p->GetProcessId() != pid)
				continue;
			auto enumerator = p->GetThreadEnumerator();
			while (auto t = enumerator->GetNextThread())
				if (t->GetClientId().ThreadId == readerTid)
					irps = objects.EnumThreadIrps(t->GetAddress());
			break;
		}
		return S_OK;
		});
	printf("  %zu objects in \\, %zu drivers, \\DosDevices -> %ls\n", root.size(), drivers.size(), (PCWSTR)dosDevices);
	auto inRoot = [&](PCWSTR name, PCWSTR type) {
		return std::any_of(root.begin(), root.end(), [&](auto& o) { return o.Name == name && o.Type == type; });
	};
	Check(inRoot(L"Driver", L"Directory") && inRoot(L"Device", L"Directory") && inRoot(L"ObjectTypes", L"Directory"), "\\ has Driver, Device, ObjectTypes");
	Check(dosDevices == L"\\??", "\\DosDevices is a symbolic link to \\??");
	auto null = std::find_if(drivers.begin(), drivers.end(), [](auto& d) { return d.Name.CompareNoCase(L"\\Driver\\Null") == 0; });
	Check(null != drivers.end() && null->DeviceCount >= 1 && null->Start != 0 && null->MajorFunctions[0] != 0, "\\Driver\\Null: its devices, image, dispatch routines");
	Check(std::any_of(drivers.begin(), drivers.end(), [](auto& d) { return d.Name.CompareNoCase(L"\\FileSystem\\Npfs") == 0; }), "\\FileSystem\\Npfs");
	for (auto& irp : irps)
		printf("  IRP 0x%llX %ls %ls (%ls)\n", irp.Address, (PCWSTR)MajorFunctionName(irp.MajorFunction), (PCWSTR)irp.DriverName, (PCWSTR)irp.FileName);
	Check(std::any_of(irps.begin(), irps.end(), [](auto& irp) { return irp.MajorFunction == 3 && irp.DriverName.CompareNoCase(L"\\FileSystem\\Npfs") == 0; }),
		"the waiting read's IRP: IRP_MJ_READ, in Npfs");
	DWORD written;
	::WriteFile(pipeWrite, "x", 1, &written, nullptr);
	::WaitForSingleObject(reader, 5000);
	::CloseHandle(reader);
	::CloseHandle(pipeRead);
	::CloseHandle(pipeWrite);

	// this process's VADs: what VirtualQuery says from the inside
	auto block = static_cast<BYTE*>(::VirtualAlloc(nullptr, 1 << 20, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
	VadTree vads;
	co_await dbg.RunAsync([&](IDebugClient* client) -> HRESULT {
		vads = KernelVadAnalyzer(client).GetTree(self);
		return S_OK;
		});
	printf("  %zu VADs (the process says %llu), %d levels\n", vads.Vads.size(), vads.Count, vads.Height());
	auto ofBlock = vads.Find(reinterpret_cast<ULONG64>(block)), ofExe = vads.Find(reinterpret_cast<ULONG64>(::GetModuleHandleW(nullptr)));
	Check(vads.Valid && !vads.Vads.empty() && std::is_sorted(vads.Vads.begin(), vads.Vads.end(), [](auto& a, auto& b) { return a.Start < b.Start; }),
		"this process's VADs, in the order of their addresses");
	Check(ofBlock >= 0 && vads.Vads[ofBlock].Start == reinterpret_cast<ULONG64>(block) && vads.Vads[ofBlock].Size() == 1 << 20 && vads.Vads[ofBlock].Private
		&& vads.Vads[ofBlock].Commit == 256 && VadProtectionName(vads.Vads[ofBlock].Protection) == L"READWRITE", "the VAD of a VirtualAlloc");
	Check(ofExe >= 0 && vads.Vads[ofExe].Type == VadType::ImageMap && vads.Vads[ofExe].FileName.Right(20).CompareNoCase(L"DebugEngineTests.exe") == 0,
		"the VAD of the program's image, and its file");
	::VirtualFree(block, 0, MEM_RELEASE);

	::SetEvent(parkedEvent);
	::WaitForSingleObject(parked, 5000);
	::CloseHandle(parked);
	::CloseHandle(parkedEvent);

	co_await dbg.Detach();
	::PostQuitMessage(0);
}
