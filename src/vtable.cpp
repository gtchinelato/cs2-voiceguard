#include "vtable.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <link.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace voiceguard {

namespace {

struct Section
{
	uintptr_t start;
	uintptr_t end;
	bool executable;

	bool Contains(uintptr_t address) const { return address >= start && address < end; }
};

struct Module
{
	uintptr_t base = 0;
	std::vector<Section> sections; // readable sections only

	bool Contains(uintptr_t address) const
	{
		return std::any_of(sections.begin(), sections.end(), [&](const Section &s) { return s.Contains(address); });
	}
	bool IsCode(uintptr_t address) const
	{
		return std::any_of(sections.begin(), sections.end(),
		                   [&](const Section &s) { return s.executable && s.Contains(address); });
	}
};

#ifdef _WIN32

bool LoadModule(const char *name, Module &module)
{
	const HMODULE handle = GetModuleHandleA((std::string(name) + ".dll").c_str());
	if (!handle)
		return false;
	const auto base = reinterpret_cast<uintptr_t>(handle);
	const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
	const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(base + dos->e_lfanew);
	const IMAGE_SECTION_HEADER *section = IMAGE_FIRST_SECTION(nt);
	module.base = base;
	for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section)
	{
		if (!(section->Characteristics & IMAGE_SCN_MEM_READ))
			continue;
		const uintptr_t start = base + section->VirtualAddress;
		module.sections.push_back({start, start + section->Misc.VirtualSize,
		                           (section->Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0});
	}
	return true;
}

#else

bool LoadModule(const char *name, Module &module)
{
	struct Search
	{
		std::string fileName;
		Module *module;
		bool found;
	} search{std::string("lib") + name + ".so", &module, false};

	dl_iterate_phdr(
		[](dl_phdr_info *info, size_t, void *data) -> int {
			auto *s = static_cast<Search *>(data);
			if (!info->dlpi_name || !std::strstr(info->dlpi_name, s->fileName.c_str()))
				return 0;
			s->module->base = info->dlpi_addr;
			for (int i = 0; i < info->dlpi_phnum; ++i)
			{
				const ElfW(Phdr) &header = info->dlpi_phdr[i];
				if (header.p_type != PT_LOAD || !(header.p_flags & PF_R))
					continue;
				const uintptr_t start = info->dlpi_addr + header.p_vaddr;
				s->module->sections.push_back({start, start + header.p_memsz, (header.p_flags & PF_X) != 0});
			}
			s->found = true;
			return 1;
		},
		&search);
	return search.found;
}

// PROT_* flags of the mapping that contains `address`, or -1.
int PageProtection(uintptr_t address)
{
	FILE *maps = std::fopen("/proc/self/maps", "r");
	if (!maps)
		return -1;
	char line[512];
	int protection = -1;
	while (std::fgets(line, sizeof(line), maps))
	{
		unsigned long long low, high;
		char perms[5] = {};
		if (std::sscanf(line, "%llx-%llx %4s", &low, &high, perms) != 3 || address < low || address >= high)
			continue;
		protection = (perms[0] == 'r' ? PROT_READ : 0) | (perms[1] == 'w' ? PROT_WRITE : 0) |
		             (perms[2] == 'x' ? PROT_EXEC : 0);
		break;
	}
	std::fclose(maps);
	return protection;
}

#endif

// Every occurrence of `needle` in the module. Executable sections are included because some
// linkers merge .rodata into the code segment.
std::vector<uintptr_t> FindBytes(const Module &module, const void *needle, size_t length)
{
	std::vector<uintptr_t> hits;
	const uint8_t first = *static_cast<const uint8_t *>(needle);
	for (const Section &s : module.sections)
	{
		if (s.end - s.start < length)
			continue;
		const auto *p = reinterpret_cast<const uint8_t *>(s.start);
		const auto *last = reinterpret_cast<const uint8_t *>(s.end - length);
		while (p <= last && (p = static_cast<const uint8_t *>(std::memchr(p, first, size_t(last - p) + 1))))
		{
			if (std::memcmp(p, needle, length) == 0)
				hits.push_back(reinterpret_cast<uintptr_t>(p));
			++p;
		}
	}
	return hits;
}

// Every 8-byte aligned pointer-sized value equal to `value`.
std::vector<uintptr_t> FindPointer(const Module &module, uintptr_t value)
{
	std::vector<uintptr_t> hits;
	for (const Section &s : module.sections)
		for (uintptr_t a = (s.start + 7) & ~uintptr_t(7); a + sizeof(uintptr_t) <= s.end; a += sizeof(uintptr_t))
			if (*reinterpret_cast<const uintptr_t *>(a) == value)
				hits.push_back(a);
	return hits;
}

// Calls fn(instructionAddress) for every `lea r64, [rip+disp32]` whose target is `target`.
template <typename Fn>
void ForEachRipLea(const Module &module, uintptr_t target, Fn fn)
{
	constexpr size_t kLeaLength = 7; // REX.W 8D /r (mod=00, rm=101) disp32
	for (const Section &s : module.sections)
	{
		if (!s.executable || s.end - s.start < kLeaLength)
			continue;
		const auto *code = reinterpret_cast<const uint8_t *>(s.start);
		const size_t size = s.end - s.start - kLeaLength;
		for (size_t i = 0; i < size; ++i)
		{
			if ((code[i] != 0x48 && code[i] != 0x4C) || code[i + 1] != 0x8D || (code[i + 2] & 0xC7) != 0x05)
				continue;
			int32_t displacement;
			std::memcpy(&displacement, code + i + 3, sizeof(displacement));
			if (s.start + i + kLeaLength + intptr_t(displacement) == target)
				fn(s.start + i);
		}
	}
}

// `name` is the raw RTTI type name (MSVC ".?AV...@@", Itanium "<length><name>...").
// exact: the name must end right after `name`; otherwise it is a prefix match.
void **FindVTableByRttiName(const Module &module, const std::string &name, bool exact)
{
	const auto names = FindBytes(module, name.c_str(), name.size() + (exact ? 1 : 0));
#ifdef _WIN32
	for (uintptr_t nameAddress : names)
	{
		// TypeDescriptor { void *vftable; void *spare; char name[]; }
		const auto typeDescriptorRva = uint32_t(nameAddress - 2 * sizeof(void *) - module.base);
		for (const Section &s : module.sections)
		{
			if (s.executable)
				continue;
			// RTTICompleteObjectLocator (x64): signature=1, offset (0 = primary vtable),
			// cdOffset, typeDescriptorRva, classDescriptorRva, selfRva.
			for (uintptr_t a = (s.start + 3) & ~uintptr_t(3); a + 24 <= s.end; a += 4)
			{
				const auto *locator = reinterpret_cast<const uint32_t *>(a);
				if (locator[3] != typeDescriptorRva || locator[0] != 1 || locator[1] != 0 ||
				    locator[5] != uint32_t(a - module.base))
					continue;
				// The vtable is preceded by a pointer to its locator.
				for (uintptr_t reference : FindPointer(module, a))
				{
					auto **vtable = reinterpret_cast<void **>(reference + sizeof(void *));
					if (module.IsCode(reinterpret_cast<uintptr_t>(vtable[0])))
						return vtable;
				}
			}
		}
	}
#else
	for (uintptr_t nameAddress : names)
	{
		// Must be the start of the string (rejects matches inside "P17Foo", "N...E").
		if (module.Contains(nameAddress - 1) && *reinterpret_cast<const char *>(nameAddress - 1) != '\0')
			continue;
		// typeinfo { void *vtable; const char *name; ... }
		for (uintptr_t nameReference : FindPointer(module, nameAddress))
		{
			const uintptr_t typeinfo = nameReference - sizeof(void *);
			// vtable { ptrdiff_t offset_to_top (0 = primary); type_info *; functions... }
			for (uintptr_t typeinfoReference : FindPointer(module, typeinfo))
			{
				if (*reinterpret_cast<const intptr_t *>(typeinfoReference - sizeof(void *)) != 0)
					continue;
				auto **vtable = reinterpret_cast<void **>(typeinfoReference + sizeof(void *));
				if (module.Contains(reinterpret_cast<uintptr_t>(vtable)) &&
				    module.IsCode(reinterpret_cast<uintptr_t>(vtable[0])))
					return vtable;
			}
		}
	}
#endif
	return nullptr;
}

} // namespace

void **FindVTable(const char *moduleName, const char *className, std::string &error)
{
	Module module;
	if (!LoadModule(moduleName, module))
	{
		error = std::string("module not loaded: ") + moduleName;
		return nullptr;
	}
#ifdef _WIN32
	const std::string name = std::string(".?AV") + className + "@@";
#else
	const std::string name = std::to_string(std::strlen(className)) + className;
#endif
	void **vtable = FindVTableByRttiName(module, name, true);
	if (!vtable)
		error = std::string("RTTI for ") + className + " not found in " + moduleName;
	return vtable;
}

void **FindVTableByRttiPrefix(const char *moduleName, const char *msvcPrefix, const char *itaniumPrefix,
                              std::string &error)
{
	Module module;
	if (!LoadModule(moduleName, module))
	{
		error = std::string("module not loaded: ") + moduleName;
		return nullptr;
	}
#ifdef _WIN32
	const char *prefix = msvcPrefix;
#else
	const char *prefix = itaniumPrefix;
#endif
	void **vtable = FindVTableByRttiName(module, prefix, false);
	if (!vtable)
		error = std::string("RTTI ") + prefix + "* not found";
	return vtable;
}

int DetectProcessVoiceDataSlot(const char *moduleName, void **vtable, int first, int last, std::string &info)
{
	Module module;
	if (!LoadModule(moduleName, module))
	{
		info = "module not loaded";
		return -1;
	}

	static const char kBroadcastString[] = "Sending voice from: %s - playerslot";
	std::vector<uintptr_t> references;
	for (uintptr_t string : FindBytes(module, kBroadcastString, sizeof(kBroadcastString) - 1))
		ForEachRipLea(module, string, [&](uintptr_t lea) { references.push_back(lea); });
	if (references.empty())
	{
		info = "voice broadcast string or its reference not found";
		return -1;
	}

	// For every slot, the smallest distance from one of its direct call targets to the string
	// reference. The broadcast function is the callee closest to (and below) the reference.
	constexpr size_t kScanLength = 0x200;
	constexpr uintptr_t kMaxDistance = 0x4000;
	constexpr uintptr_t kNone = ~uintptr_t(0);
	std::vector<uintptr_t> distance(size_t(last - first + 1), kNone);
	uintptr_t best = kNone;
	for (int slot = first; slot <= last; ++slot)
	{
		const auto function = reinterpret_cast<uintptr_t>(vtable[slot]);
		if (!module.IsCode(function) || !module.IsCode(function + kScanLength))
			continue;
		const auto *code = reinterpret_cast<const uint8_t *>(function);
		for (size_t i = 0; i + 5 < kScanLength; ++i)
		{
			// End of the function: "ret; int3" or "int3; int3" padding.
			if ((code[i] == 0xC3 && code[i + 1] == 0xCC) || (code[i] == 0xCC && code[i + 1] == 0xCC))
				break;
			if (code[i] != 0xE8) // call rel32
				continue;
			int32_t relative;
			std::memcpy(&relative, code + i + 1, sizeof(relative));
			const uintptr_t callee = function + i + 5 + intptr_t(relative);
			if (!module.IsCode(callee))
				continue;
			for (uintptr_t reference : references)
			{
				if (callee <= reference && reference - callee < kMaxDistance)
				{
					uintptr_t &d = distance[size_t(slot - first)];
					d = std::min(d, reference - callee);
					best = std::min(best, d);
				}
			}
		}
	}

	int found = -1;
	int matches = 0;
	for (int slot = first; slot <= last; ++slot)
	{
		if (best != kNone && distance[size_t(slot - first)] == best)
		{
			found = slot;
			++matches;
		}
	}
	if (matches != 1)
	{
		info = "ambiguous or no match (" + std::to_string(matches) + " slots)";
		return -1;
	}
	info = "slot " + std::to_string(found) + " calls the voice broadcast";
	return found;
}

int DetectSendNetMessageSlot(const char *moduleName, void **peerListMsgVTable, std::string &info)
{
	Module module;
	if (!LoadModule(moduleName, module))
	{
		info = "module not loaded";
		return -1;
	}

	int found = -1;
	int callSites = 0;
	bool conflict = false;
	ForEachRipLea(module, reinterpret_cast<uintptr_t>(peerListMsgVTable), [&](uintptr_t lea) {
		// Look back up to 0x20 bytes for `call qword ptr [reg+disp8]` (FF 50+r disp8) or
		// `call qword ptr [reg+disp32]` (FF 90+r disp32): client->SendNetMessage(&msg, ...).
		const auto *code = reinterpret_cast<const uint8_t *>(lea);
		for (size_t back = 3; back <= 0x20; ++back)
		{
			const uint8_t *call = code - back;
			if (!module.IsCode(reinterpret_cast<uintptr_t>(call)) || call[0] != 0xFF)
				continue;
			int32_t displacement = -1;
			if (back == 3 && call[1] >= 0x50 && call[1] <= 0x57 && call[1] != 0x54)
				displacement = call[2];
			else if (back >= 6 && call[1] >= 0x90 && call[1] <= 0x97 && call[1] != 0x94)
				std::memcpy(&displacement, call + 2, sizeof(displacement));
			if (displacement <= 0 || displacement % int32_t(sizeof(void *)) != 0)
				continue;

			const int slot = displacement / int32_t(sizeof(void *));
			conflict = conflict || (found >= 0 && found != slot);
			found = slot;
			++callSites;
			return;
		}
	});

	if (conflict)
	{
		info = "call sites disagree";
		return -1;
	}
	if (found < 0)
	{
		info = "peer list send site not found";
		return -1;
	}
	info = "slot " + std::to_string(found) + " (" + std::to_string(callSites) + " call site)";
	return found;
}

bool IsCodeInModule(const char *moduleName, const void *address)
{
	Module module;
	return LoadModule(moduleName, module) && module.IsCode(reinterpret_cast<uintptr_t>(address));
}

namespace {

// Atomically writes `value` into a (normally read-only) vtable slot; returns the old value.
bool WriteSlot(void **slot, void *value, void **previous, std::string &error)
{
#ifdef _WIN32
	DWORD oldProtection;
	if (!VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &oldProtection))
	{
		error = "VirtualProtect failed";
		return false;
	}
	*previous = InterlockedExchangePointer(slot, value);
	VirtualProtect(slot, sizeof(void *), oldProtection, &oldProtection);
#else
	const long pageSize = sysconf(_SC_PAGESIZE);
	const uintptr_t page = reinterpret_cast<uintptr_t>(slot) & ~uintptr_t(pageSize - 1);
	const size_t length = reinterpret_cast<uintptr_t>(slot) + sizeof(void *) - page;
	const int protection = PageProtection(page); // vtables live in .data.rel.ro
	if (protection < 0)
	{
		error = "could not read the page protection from /proc/self/maps";
		return false;
	}
	if (mprotect(reinterpret_cast<void *>(page), length, protection | PROT_READ | PROT_WRITE) != 0)
	{
		error = "mprotect failed";
		return false;
	}
	*previous = __atomic_exchange_n(slot, value, __ATOMIC_SEQ_CST);
	mprotect(reinterpret_cast<void *>(page), length, protection);
#endif
	return true;
}

} // namespace

bool VTableHook::Install(void **vtable, int slot, void *detour, std::string &error)
{
	void *original = nullptr;
	if (!WriteSlot(&vtable[slot], detour, &original, error))
		return false;
	m_VTable = vtable;
	m_Slot = slot;
	m_Detour = detour;
	m_Original = original;
	return true;
}

bool VTableHook::IsOutermost() const
{
	return !m_VTable || m_VTable[m_Slot] == m_Detour;
}

bool VTableHook::Uninstall(std::string &error)
{
	if (!m_VTable)
		return true;
	if (!IsOutermost())
	{
		error = "another plugin hooked vtable slot " + std::to_string(m_Slot) + " after us; unload it first";
		return false;
	}
	void *ignored;
	if (!WriteSlot(&m_VTable[m_Slot], m_Original, &ignored, error))
		return false;
	*this = VTableHook{};
	return true;
}

} // namespace voiceguard
