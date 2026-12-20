#pragma once

#include <vector>
#include "KernelAnalyzerBase.h"
#include "KernelObjectAnalyzer.h"

namespace DebugX::Analysis {
	// nt!_MI_VAD_TYPE (not in the public symbols)
	enum class VadType {
		None,
		DevicePhysicalMemory,
		ImageMap,
		Awe,
		WriteWatch,
		LargePages,
		RotatePhysical,
		LargePageSection,
	};

	// a virtual address descriptor: a range of a process's address space that is reserved, committed or mapped
	struct KernelVad {
		ULONG64 Address{ 0 };			// the _MMVAD_SHORT (of a private range) or _MMVAD
		ULONG64 Start{ 0 }, End{ 0 };	// the first address and the last (inclusive)
		ULONG64 Commit{ 0 };			// the commit charge, in pages
		bool HasCommit{ false };		// Commit is known (0 is none, then; some VADs keep no charge)
		VadType Type{ VadType::None };
		ULONG Protection{ 0 };			// the memory manager's (VadProtectionName)
		bool Private{ false };			// else a view of a section
		bool HasFlags{ false };			// Type, Protection, Private are known (the symbols have the flags)
		ULONG64 ControlArea{ 0 };		// a section's; 0 for private memory
		ULONG64 FileObject{ 0 };		// 0: the section is backed by the paging file
		CString FileName;
		// its place in the tree: indices in VadTree::Vads, -1 for none
		int Parent{ -1 }, Left{ -1 }, Right{ -1 };
		int Depth{ 0 };					// 0: the root

		ULONG64 Size() const {
			return End - Start + 1;
		}
		// private memory with nothing committed: there is nothing to read
		bool IsReserved() const {
			return HasFlags && Private && HasCommit && Commit == 0;
		}
	};

	struct VadTree {
		std::vector<KernelVad> Vads;	// in the order of their addresses
		int Root{ -1 };
		ULONG64 Count{ 0 };				// what the process says it has (_EPROCESS.VadCount)
		bool Valid{ false };			// false: the kernel's symbols lack what this takes, or the kernel is a 32-bit one
		bool Complete{ true };			// false: a node could not be read, or the links go round

		// the one an address is in; -1 if none
		int Find(ULONG64 address) const;
		int Height() const;				// the levels; 0: empty

		// the part of the tree under a VAD, itself included: they are next to each other in Vads
		struct Range {
			int First{ 0 }, Last{ -1 };		// (inclusive)

			int Count() const {
				return Last - First + 1;
			}
			bool Contains(int index) const {
				return index >= First && index <= Last;
			}
		};
		Range Subtree(int root) const;
		int Height(const Range& range) const;
	};

	//
	// The VADs of a process, from the AVL tree at _EPROCESS.VadRoot (64-bit kernels, Windows 8.1 and later). The flags have
	// moved around between versions (CommitCharge, too, was a bit field of u1 and is a field of its own since): where they
	// are always comes from the symbols.
	//
	class KernelVadAnalyzer : public KernelAnalyzerBase {
	public:
		explicit KernelVadAnalyzer(IDebugClient* client, PCSTR module = "nt");

		// process: the _EPROCESS
		VadTree GetTree(ULONG64 process) const;

		// The first address from start to end (inclusive) that can be read, page by page, in the process the debugger looks
		// at; 0: none. What is reserved or paged out cannot be. A range can be terabytes: it gives up after a while, and
		// 'searched' is how much it went through.
		ULONG64 FindReadable(ULONG64 start, ULONG64 end, ULONG64& searched) const;

		// a bound on a walk: memory that changes under a live system could make it endless
		static constexpr size_t MaxVads = 100000;

	private:
		KernelObjectAnalyzer m_Objects;
	};

	// "Private", "Image", "Mapped File", "Pagefile Section", ...
	CString VadKindName(const KernelVad& vad);
	// "READWRITE", "EXECUTE_WRITECOPY", "READWRITE | GUARD", ...
	CString VadProtectionName(ULONG protection);
}
