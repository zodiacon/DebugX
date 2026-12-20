#include "pch.h"
#include "KernelAnalyzerBase.h"
#include <unordered_map>
#include <string>
#include <DbgModel.h>

using namespace DebugX::Analysis;

namespace {
	// A lookup the symbols answer is remembered -- one they cannot answer as well: a type or field the kernel's PDB does
	// not have (public symbols lack some) is looked for through all of them each time, which is slow, and a walk of the
	// processes asks for each one. Keyed by the kernel's base too: another target can have another kernel.
	// Not a failure without the kernel's PDB, though (none loaded yet, as on a kernel over a connection at first, or
	// exports only): remembered, it would hold for the rest of the session, after the symbols have come.
	struct Key {
		ULONG64 Base;
		ULONG TypeId;
		std::string Name;
		bool operator==(const Key& other) const {
			return Base == other.Base && TypeId == other.TypeId && Name == other.Name;
		}
	};
	struct KeyHash {
		size_t operator()(const Key& k) const {
			return std::hash<ULONG64>()(k.Base) ^ (std::hash<ULONG>()(k.TypeId) << 1) ^ std::hash<std::string>()(k.Name);
		}
	};
}

KernelAnalyzerBase::KernelAnalyzerBase(IDebugClient* client, PCSTR module) : m_Module(module) {
	m_Symbols = client;
	m_Client = client;
	m_Data = client;
	ATLASSERT(m_Symbols && m_Client && m_Data);

	m_Symbols->GetModuleByModuleName(m_Module, 0, nullptr, &m_NtBase);
}

IDebugClient7* KernelAnalyzerBase::Client() const {
	return m_Client.p;
}

IDebugSymbols3* KernelAnalyzerBase::Symbols() const {
	return m_Symbols.p;
}

IDebugDataSpaces4* KernelAnalyzerBase::Data() const {
	return m_Data.p;
}

ULONG64 KernelAnalyzerBase::KernelBase() const {
	return m_NtBase;
}

bool KernelAnalyzerBase::HasKernelSymbols(IUnknown* symbols, ULONG64 base) {
	CComQIPtr<IDebugSymbols> spSymbols(symbols);
	DEBUG_MODULE_PARAMETERS params;
	if (base == 0 || !spSymbols || FAILED(spSymbols->GetModuleParameters(1, &base, 0, &params)))
		return false;
	switch (params.SymbolType) {
		case DEBUG_SYMTYPE_NONE:
		case DEBUG_SYMTYPE_DEFERRED:
		case DEBUG_SYMTYPE_EXPORT:
			return false;
	}
	return true;
}

bool KernelAnalyzerBase::HasKernelSymbols() const {
	return HasKernelSymbols(m_Symbols, m_NtBase);
}

int KernelAnalyzerBase::GetFieldOffset(ULONG typeId, PCSTR name) const {
	// (-1: no such field, or no such type -- 0)
	static std::unordered_map<Key, int, KeyHash> offsets;
	Key key{ KernelBase(), typeId, name };
	if (auto it = offsets.find(key); it != offsets.end())
		return it->second;

	ULONG offset;
	int result = typeId != 0 && SUCCEEDED(Symbols()->GetFieldOffset(KernelBase(), typeId, name, &offset)) ? static_cast<int>(offset) : -1;
	if (result >= 0 || (typeId != 0 && HasKernelSymbols()))
		offsets.insert({ std::move(key), result });
	return result;
}

ULONG KernelAnalyzerBase::GetTypeId(PCSTR name) const {
	// (0: no such type)
	static std::unordered_map<Key, ULONG, KeyHash> typeIds;
	Key key{ KernelBase(), 0, name };
	if (auto it = typeIds.find(key); it != typeIds.end())
		return it->second;

	ULONG id;
	if (FAILED(Symbols()->GetTypeId(KernelBase(), name, &id)))
		id = 0;
	if (id || HasKernelSymbols())
		typeIds.insert({ std::move(key), id });
	return id;
}

// (IDebugSymbols has the offset of a field only, not its bits: the debugger data model's types do)
KernelAnalyzerBase::BitField KernelAnalyzerBase::GetBitField(PCSTR typeName, PCSTR name) const {
	static std::unordered_map<Key, BitField, KeyHash> fields;
	Key key{ KernelBase(), 0, std::string(typeName) + "." + name };
	if (auto it = fields.find(key); it != fields.end())
		return it->second;

	auto find = [&] {
		BitField field;
		CComQIPtr<IHostDataModelAccess> access(m_Client);
		CComPtr<IDataModelManager> manager;
		CComPtr<IDebugHost> host;
		if (!access || FAILED(access->GetDataModel(&manager, &host)))
			return field;
		CComQIPtr<IDebugHostSymbols> symbols(host);
		CComPtr<IDebugHostContext> context;
		CComPtr<IDebugHostModule> module;
		CComPtr<IDebugHostType> type;
		CComPtr<IDebugHostSymbolEnumerator> children;
		CComPtr<IDebugHostSymbol> symbol;
		if (!symbols || FAILED(host->GetCurrentContext(&context)) || FAILED(symbols->FindModuleByName(context, CA2W(m_Module), &module))
			|| FAILED(module->FindTypeByName(CA2W(typeName), &type))
			|| FAILED(type->EnumerateChildren(SymbolField, CA2W(name), &children)) || FAILED(children->GetNext(&symbol)))
			return field;
		CComQIPtr<IDebugHostField> hostField(symbol);
		CComPtr<IDebugHostType> fieldType;
		ULONG64 offset = 0;
		ULONG shift = 0, width = 0;
		if (hostField && SUCCEEDED(hostField->GetOffset(&offset)) && SUCCEEDED(hostField->GetType(&fieldType))
			&& SUCCEEDED(fieldType->GetBitField(&shift, &width)))
			field = { static_cast<ULONG>(offset), shift, width };
		return field;
	};
	auto field = find();
	if (field || HasKernelSymbols())
		fields.insert({ std::move(key), field });
	return field;
}
