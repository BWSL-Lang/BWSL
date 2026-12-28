#include "core/bwsl_symbol_table.h"
#include <cstdio>
#include <vector>

using namespace BWSL;

struct Fixture {
    std::vector<u8> memory = std::vector<u8>(8 * 1024 * 1024);
    BWSL_Arena arena;
    SymbolTableData table;

    Fixture() {
        arena.Initialize(memory.data(), memory.size());
        SymbolTable::Init(&table, &arena);
    }
};

static u32 IndexOf(const SymbolTableData& table, const Symbol* symbol) {
    return symbol ? static_cast<u32>(symbol - table.symbols.data) : INVALID_INDEX;
}

// Independent oracle: preserve the original full-array lookup semantics.
static Symbol* LinearLookup(SymbolTableData& table, u32 hash,
                            bool filterNamespace = false,
                            NamespaceKind ns = NamespaceKind::GLOBAL,
                            u32 module = INVALID_INDEX) {
    for (u32 i = table.symbols.count; i > 0;) {
        Symbol& symbol = table.symbols[--i];
        if (symbol.name.nameHash != hash) continue;
        if (filterNamespace && (symbol.namespaceKind != ns ||
            (ns == NamespaceKind::MODULE && symbol.moduleIndex != module))) continue;
        return &symbol;
    }
    return nullptr;
}

static void CheckLookups(SymbolTableData& table, const std::vector<ArenaString>& names) {
    for (const auto& name : names) {
        assert(SymbolTable::LookupByHash(&table, name.nameHash) ==
               LinearLookup(table, name.nameHash));
        for (auto ns : {NamespaceKind::GLOBAL, NamespaceKind::MODULE,
                        NamespaceKind::RESOURCES, NamespaceKind::ATTRIBUTES}) {
            for (u32 module : {INVALID_INDEX, 0u, 1u}) {
                Symbol* expected = LinearLookup(table, name.nameHash, true, ns, module);
                assert(SymbolTable::Lookup(&table, name, ns, module) == expected);
                assert(SymbolTable::FindSymbolInAliasScope(&table, name.nameHash, ns, module) == expected);
            }
        }
        assert(SymbolTable::LookupResource(&table, name) ==
               LinearLookup(table, name.nameHash, true, NamespaceKind::RESOURCES));
    }
}

static void TestCollisionsAndScopeGrowth() {
    Fixture fixture;
    auto& table = fixture.table;
    const auto name = ArenaString::MakeHashOnly("indexed_outer");
    std::vector<ArenaString> names{name};
    // Find two different names in the same bucket; leave the last one absent.
    for (u32 i = 0; names.size() < 3; ++i) {
        auto candidate = ArenaString::MakeHashOnly("bucket_collision_" + std::to_string(i));
        if (SymbolTable::SymbolBucket(&table, candidate.nameHash) ==
            SymbolTable::SymbolBucket(&table, name.nameHash)) names.push_back(candidate);
    }
    CheckLookups(table, names);
    SymbolTable::ExitScope(&table); // Global and empty scopes are no-ops.
    SymbolTable::EnterScope(&table);
    SymbolTable::ExitScope(&table);
    assert(SymbolTable::AddSymbol(&table, name, SymbolKind::PASS));
    assert(SymbolTable::AddSymbol(&table, names[1], SymbolKind::PASS));
    assert(!SymbolTable::AddSymbol(&table, name, SymbolKind::PASS));
    CheckLookups(table, names);
    SymbolTable::EnterScope(&table);
    assert(SymbolTable::AddSymbol(&table, name, SymbolKind::PASS));
    SymbolTable::EnterScope(&table);
    assert(SymbolTable::AddSymbol(&table, names[1], SymbolKind::PASS));
    assert(SymbolTable::AddSymbol(&table, name, SymbolKind::PASS));
    for (u32 i = 0; i < 1200; ++i) {
        names.push_back(ArenaString::MakeHashOnly("growth_" + std::to_string(i)));
        assert(SymbolTable::AddSymbol(&table, names.back(), SymbolKind::PASS));
    }
    assert(table.symbolBucketHeads.count >= 1200);
    CheckLookups(table, names);
    const u32 retainedCapacity = table.symbolBucketHeads.count;
    SymbolTable::ExitScope(&table);
    assert(IndexOf(table, SymbolTable::LookupByHash(&table, name.nameHash)) == 2);
    CheckLookups(table, names);
    SymbolTable::ExitScope(&table);
    assert(IndexOf(table, SymbolTable::LookupByHash(&table, name.nameHash)) == 0);
    assert(table.symbolBucketHeads.count == retainedCapacity);
    CheckLookups(table, names);
    // Reuse truncated slots repeatedly: removed names must never reappear.
    for (u32 i = 0; i < 30; ++i) {
        SymbolTable::EnterScope(&table);
        assert(SymbolTable::AddSymbol(&table, names[i + 3], SymbolKind::PASS));
        CheckLookups(table, names);
        SymbolTable::ExitScope(&table);
    }
    CheckLookups(table, names);
}

static void TestOverloadsAndResources() {
    Fixture fixture;
    auto& table = fixture.table;
    const auto name = ArenaString::MakeHashOnly("indexed_shared");
    const auto floatMask = MakeOverloadMask(CoreType::FLOAT);
    const auto intMask = MakeOverloadMask(CoreType::INT);
    auto addFunction = [&](OverloadTypeMask mask, NamespaceKind ns, u32 module) {
        Symbol* symbol = SymbolTable::AddSymbol(&table, name, SymbolKind::FUNCTION, ns, module);
        assert(symbol);
        table.functions[symbol->index].paramTypeMasks.Push(&fixture.arena, mask);
        return IndexOf(table, symbol);
    };
    const u32 globalFloat = addFunction(floatMask, NamespaceKind::GLOBAL, INVALID_INDEX);
    const u32 globalInt = addFunction(intMask, NamespaceKind::GLOBAL, INVALID_INDEX);
    const u32 moduleFloat = addFunction(floatMask, NamespaceKind::MODULE, 0);
    addFunction(intMask, NamespaceKind::MODULE, 1);
    Symbol* resource = SymbolTable::AddResource(&table, name);
    assert(resource);
    table.resources[resource->index].stageFlags = 1; // Vertex only.
    assert(SymbolTable::AddAttribute(&table, name));
    assert(SymbolTable::ValidateResourceAccess(&table, name, ShaderStage::Vertex));
    assert(!SymbolTable::ValidateResourceAccess(&table, name, ShaderStage::Fragment));
    auto lookup = [&](OverloadTypeMask mask, NamespaceKind ns, u32 module) {
        return IndexOf(table, SymbolTable::LookupFunctionOverloadInNamespace(
            &table, name, &mask, 1, ns, module));
    };
    assert(lookup(floatMask, NamespaceKind::GLOBAL, INVALID_INDEX) == globalFloat);
    assert(lookup(intMask, NamespaceKind::GLOBAL, INVALID_INDEX) == globalInt);
    assert(lookup(floatMask, NamespaceKind::MODULE, 0) == moduleFloat);
    assert(lookup(floatMask, NamespaceKind::MODULE, 1) == INVALID_INDEX);
    SymbolTable::EnterScope(&table);
    const u32 localFloat = addFunction(floatMask, NamespaceKind::GLOBAL, INVALID_INDEX);
    assert(lookup(floatMask, NamespaceKind::GLOBAL, INVALID_INDEX) == localFloat);
    assert(lookup(intMask, NamespaceKind::GLOBAL, INVALID_INDEX) == globalInt);
    SymbolTable::ExitScope(&table);
    assert(lookup(floatMask, NamespaceKind::GLOBAL, INVALID_INDEX) == globalFloat);
    CheckLookups(table, {name});
}

static void TestMixedOperationsAgainstLinearLookup() {
    Fixture fixture;
    auto& table = fixture.table;
    std::vector<ArenaString> names;
    for (u32 i = 0; i < 192; ++i)
        names.push_back(ArenaString::MakeHashOnly("mixed_" + std::to_string(i)));
    // Deterministic random operations cover successful/rejected insertion,
    // shadowing, module ownership, empty scopes, and repeated slot reuse.
    u32 state = 0x13579bdfu;
    auto random = [&]() {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    };
    for (u32 step = 0; step < 5000; ++step) {
        const u32 operation = random() % 16;
        if (operation == 0 && table.currentScope < 12) {
            SymbolTable::EnterScope(&table);
        } else if (operation == 1) {
            SymbolTable::ExitScope(&table);
        } else {
            const auto name = names[random() % names.size()];
            const auto ns = static_cast<NamespaceKind>(random() % 4);
            const u32 module = ns == NamespaceKind::MODULE ? random() % 2 : INVALID_INDEX;
            bool duplicate = false;
            for (u32 i = table.scopeStartIndices[table.currentScope]; i < table.symbols.count; ++i) {
                const Symbol& sym = table.symbols[i];
                if (sym.name == name && sym.namespaceKind == ns && sym.moduleIndex == module)
                    duplicate = true;
            }
            assert((SymbolTable::AddSymbol(&table, name, SymbolKind::PASS, ns, module) == nullptr) == duplicate);
        }
        if (step % 32 == 0) CheckLookups(table, names);
    }
    while (table.currentScope > 0) {
        SymbolTable::ExitScope(&table);
        CheckLookups(table, names);
    }
}

static void TestModuleLocalsShadowMembers() {
    Fixture fixture;
    auto& table = fixture.table;
    const auto name = ArenaString::MakeHashOnly("key");
    const auto other = ArenaString::MakeHashOnly("only_in_pipeline");
    assert(SymbolTable::AddSymbol(&table, other, SymbolKind::VARIABLE));
    table.inModuleScope = true;
    table.currentModuleIndex = 0;
    const u32 member = IndexOf(table, SymbolTable::AddSymbol(
        &table, name, SymbolKind::EVAL_CONSTANT, NamespaceKind::MODULE, 0));
    assert(member != INVALID_INDEX);
    auto lookup = [&]() { return IndexOf(table, SymbolTable::LookupAny(&table, name)); };
    assert(lookup() == member);
    SymbolTable::EnterScope(&table);
    const u32 param = IndexOf(table, SymbolTable::AddSymbol(&table, name, SymbolKind::VARIABLE));
    assert(param != INVALID_INDEX && lookup() == param);
    assert(!SymbolTable::LookupAny(&table, other));
    assert(IndexOf(table, SymbolTable::Lookup(&table, name, NamespaceKind::MODULE, 0)) == member);
    SymbolTable::EnterScope(&table);
    const u32 local = IndexOf(table, SymbolTable::AddSymbol(&table, name, SymbolKind::VARIABLE));
    assert(local != INVALID_INDEX && lookup() == local);
    SymbolTable::ExitScope(&table);
    assert(lookup() == param);
    SymbolTable::ExitScope(&table);
    assert(lookup() == member);
}

static void TestSwizzleNames() {
    u8 lanes[4] = {};
    u32 count = 0;
    // Two members assigned the same initial bucket must still decode by
    // their own spelling. Use the interner's explicit test input.
    const u32 bucket = Utils::HashStr("bgra");
    const u32 other = ReverseLookup::InternWithHash(bucket, "name", 4);
    const u32 swizzle = ReverseLookup::InternWithHash(bucket, "bgra", 4);
    assert(other != swizzle);
    assert(!Utils::DecodeSwizzleByHash(other, 4, lanes, &count));
    assert(Utils::DecodeSwizzleByHash(swizzle, 4, lanes, &count));
    assert(count == 4 && lanes[0] == 2 && lanes[1] == 1 && lanes[2] == 0 && lanes[3] == 3);

    for (const char* alphabet : {"xyzw", "rgba"}) {
        for (u16 n = 1; n <= 4; ++n) {
            for (u32 bits = 0; bits < (1u << (n * 2)); ++bits) {
                char text[4] = {};
                for (u16 i = 0; i < n; ++i) text[i] = alphabet[(bits >> (2 * i)) & 3];
                const u32 id = ReverseLookup::Intern(text, n);
                for (u16 hint : {u16(0), n}) {
                    assert(Utils::DecodeSwizzleByHash(id, hint, lanes, &count));
                    assert(count == n);
                    for (u16 i = 0; i < n; ++i) assert(lanes[i] == ((bits >> (2 * i)) & 3));
                }
            }
        }
    }
    for (const char* bad : {"", "xg", "ax", "xY", "xyzwx", "abc", "position"})
        assert(!Utils::DecodeSwizzleByHash(ReverseLookup::Intern(bad), 0, lanes, &count));
    assert(!Utils::DecodeSwizzleByHash(ReverseLookup::Intern("xyz"), 2, lanes, &count));
}

static void TestAlternateNameIds() {
    auto add = [](u32 key, const std::string& text) {
        return ReverseLookup::InternWithHash(key, text.data(), static_cast<u16>(text.size()));
    };
    for (const char* primary : {"position", "dynamic_primary"}) {
        const u32 key = ReverseLookup::Intern(primary);
        std::vector<std::pair<std::string, u32>> names;
        for (u32 i = 0; i < 32; ++i) {
            std::string text = "alternate_" + std::to_string(i);
            u32 id = add(key, text);
            assert(id != key);
            names.emplace_back(text, id);
        }
        // A later name can need a key already assigned as an alternative.
        const u32 secondary = names.front().second;
        const u32 nested = add(secondary, "another_name");
        assert(nested != secondary && nested != key);
        assert(add(secondary, "another_name") == nested);
        assert(ReverseLookup::GetString(nested) == "another_name");
        for (auto it = names.rbegin(); it != names.rend(); ++it) {
            assert(add(key, it->first) == it->second);
            assert(ReverseLookup::GetString(it->second) == it->first);
        }
        assert(ReverseLookup::Intern(primary) == key);
        assert(ReverseLookup::GetString(key) == primary);
    }
}

int main() {
    TestCollisionsAndScopeGrowth();
    TestOverloadsAndResources();
    TestModuleLocalsShadowMembers();
    TestMixedOperationsAgainstLinearLookup();
    TestSwizzleNames();
    TestAlternateNameIds();
    std::printf("Symbol table: collisions, growth, scopes, namespaces, overloads, resources, and differential checks PASS (Symbol: %zu bytes)\n", sizeof(Symbol));
}
