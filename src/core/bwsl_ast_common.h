#pragma once

#include "bwsl_defs.h"
#include "bwsl_arena.h"
#include "bwsl_types.h"

namespace BWSL {

using BWSL_Arena = Memory::BWEMemoryArena;

// Resource features refer to declarations (0..254), before live resources
// are packed into 32 physical slots. Keep the existing low mask fields for
// callers that use only declarations 0..31.
struct ExtendedResourceMask {
    u32 words[7]{};

    bool Contains(u32 lowMask, u8 index) const {
        if (index == 0xFF) return false;
        const u32 word = index < 32 ? lowMask : words[index / 32 - 1];
        return (word & (1u << (index % 32))) != 0;
    }

    void Set(u32& lowMask, u8 index) {
        if (index == 0xFF) return;
        u32& word = index < 32 ? lowMask : words[index / 32 - 1];
        word |= 1u << (index % 32);
    }

    bool Empty() const {
        for (u32 word : words) if (word) return false;
        return true;
    }
};

// Arena-allocated dynamic array - used by both AST implementations
template<typename T>
struct ArenaArray {
    T* data;
    u32 count;
    u32 capacity;

    ArenaArray() : data(nullptr), count(0), capacity(0) {}

    void Init(BWSL_Arena* arena, u32 initialCapacity = 8) {
        capacity = initialCapacity;
        count = 0;
        data = (T*)arena->Allocate(sizeof(T) * capacity, alignof(T));
    }

    void Push(BWSL_Arena* arena, const T& item) {
        if (count >= capacity) {
            u32 newCapacity = capacity > 0 ? capacity * 2 : 1;
            T* newData = (T*)arena->Allocate(sizeof(T) * newCapacity, alignof(T));
            for (u32 i = 0; i < count; ++i) {
                newData[i] = data[i];
            }
            data = newData;
            capacity = newCapacity;
        }
        data[count++] = item;
    }

    T& operator[](u32 index) { return data[index]; }
    const T& operator[](u32 index) const { return data[index]; }
};

struct LiteralValue {
    enum Type { FLOAT, INT, UINT, BOOL, STRING, FLOAT2, FLOAT3, FLOAT4, INT2, INT3, INT4, UINT2, UINT3, UINT4, INT64, UINT64, DOUBLE };
    Type type;
    union {
        u64 wideBits; // Exact representation of INT64, UINT64 or DOUBLE.
        float floatValue;
        int intValue;
        unsigned int uintValue;
        bool boolValue;
        ArenaString stringValue;
        float floatVec[4];  // For FLOAT2, FLOAT3, FLOAT4
        int intVec[4];      // For INT2, INT3, INT4
        unsigned int uintVec[4]; // For UINT2, UINT3, UINT4
    };

    bool IsWideScalar() const {
        return type == INT64 || type == UINT64 || type == DOUBLE;
    }

    // Helper to check if this is a vector type
    bool IsVector() const {
        return type >= FLOAT2 && type <= UINT4;
    }

    // Get component count for vector types
    u8 VectorSize() const {
        switch (type) {
            case FLOAT2: case INT2: case UINT2: return 2;
            case FLOAT3: case INT3: case UINT3: return 3;
            case FLOAT4: case INT4: case UINT4: return 4;
            default: return 1;
        }
    }
};

// Use the same argument types for folded constants and overload resolution.
inline TypeInfo MakeTypeInfoForConstant(const LiteralValue& value) {
    switch (value.type) {
        case LiteralValue::INT64:  return TYPE_INFO(CoreType::INT64,  1, 0);
        case LiteralValue::UINT64: return TYPE_INFO(CoreType::UINT64, 1, 0);
        case LiteralValue::DOUBLE: return TYPE_INFO(CoreType::DOUBLE, 1, 0);
        case LiteralValue::FLOAT:  return TYPE_INFO(CoreType::FLOAT,  1, 0);
        case LiteralValue::INT:    return TYPE_INFO(CoreType::INT,    1, 0);
        case LiteralValue::UINT:   return TYPE_INFO(CoreType::UINT,   1, 0);
        case LiteralValue::BOOL:   return TYPE_INFO(CoreType::BOOL,   1, 0);
        case LiteralValue::FLOAT2: return TYPE_INFO(CoreType::FLOAT2, 2, 0);
        case LiteralValue::FLOAT3: return TYPE_INFO(CoreType::FLOAT3, 3, 0);
        case LiteralValue::FLOAT4: return TYPE_INFO(CoreType::FLOAT4, 4, 0);
        case LiteralValue::INT2:   return TYPE_INFO(CoreType::INT2,   2, 0);
        case LiteralValue::INT3:   return TYPE_INFO(CoreType::INT3,   3, 0);
        case LiteralValue::INT4:   return TYPE_INFO(CoreType::INT4,   4, 0);
        case LiteralValue::UINT2:  return TYPE_INFO(CoreType::UINT2,  2, 0);
        case LiteralValue::UINT3:  return TYPE_INFO(CoreType::UINT3,  3, 0);
        case LiteralValue::UINT4:  return TYPE_INFO(CoreType::UINT4,  4, 0);
        default:                   return TYPE_INFO(CoreType::INVALID, 0, 0);
    }
}

// Common AST node types
enum class ASTNodeType : u8 {
    PIPELINE,
    MODULE,
    PASS,
    FUNCTION,
    ATTRIBUTE_DECL,
    RESOURCE_DECL,
    VARIABLE_DECL,
    ASSIGNMENT,
    BINARY_OP,
    UNARY_OP,
    FUNCTION_CALL,
    MEMBER_ACCESS,
    ARRAY_ACCESS,
    LITERAL,
    IDENTIFIER,
    VARIANT_DECL,
    ENUM_DECL,
    BLOCK,
    IF_STATEMENT,
    FOR_CSTYLE,
    FOR_RANGE,
    FOR_COLLECTION,
    LOOP,
    RETURN,
    USE_ATTRIBUTES,
    VERTEX_STAGE,
    FRAGMENT_STAGE,
    COMPUTE_STAGE,
    STRUCT_DECL,
    MODULE_FUNCTION,
    CONSTRAINT_DECL,
    PATTERN_MATCH_ARM,
    PATTERN_MATCH,
    SWITCH_CASE,
    SWITCH,
    TERNARY_EXPRESSION,
    BREAK_STATEMENT,
    SKIP_STATEMENT,
    DISCARD_STATEMENT,
    COMPUTE_GRAPH,
    TYPE_PATTERN_MATCH,
    TYPE_PATTERN_ARM,
    EVAL_BLOCK,
    EVAL_IF,
    INVALID = 0xFF
};

enum class ResourceType : u8 {
    CBUFFER,
    BUFFER,
    TEXTURE2D,
    TEXTURE3D,
    TEXTURECUBE,
    TEXTURE2DARRAY,
    SAMPLER
};

enum class StorageClass : u8 {
    Default = 0,
    Shared = 1,
};

enum class BinaryOpType : u8 {
    ADD,
    SUBTRACT,
    MULTIPLY,
    DIVIDE,
    EQUALS,
    NOT_EQUALS,
    LESS,
    GREATER,
    AND,
    OR,
    MODULO,
    LESS_EQUAL,
    GREATER_EQUAL,
    BITWISE_AND,
    BITWISE_OR,
    BITWISE_XOR,
    LEFT_SHIFT,
    RIGHT_SHIFT,
};

enum class UnaryOpType : u8 {
    NEGATE,
    NOT,
    BITWISE_NOT,
    PRE_INCREMENT,   // ++x
    PRE_DECREMENT,   // --x
    POST_INCREMENT,  // x++
    POST_DECREMENT,  // x--
    ADDRESS_OF,      // ^x (get address)
    DEREFERENCE,     // x^ (dereference pointer)
};

namespace VariantDecl {
    constexpr u32 AUTO_VALUE = 0xFFFFFFFF;
}

// Function call flags - used by both AST implementations
namespace FunctionCallFlags {
    constexpr u8 IS_INTRINSIC         = 0x01;
    constexpr u8 IS_MODULE_FUNCTION   = 0x02;
    constexpr u8 TYPE_VALIDATED       = 0x04;
    constexpr u8 NEEDS_CUSTOM_IMPL    = 0x08;
    constexpr u8 IS_TEXTURE_OP        = 0x10;
    constexpr u8 IS_WAVE_OP           = 0x20;
    constexpr u8 IS_COMPILE_TIME_EVAL = 0x40;
    constexpr u8 IS_METHOD_CALL       = 0x80;  // Method call on object (e.g., shape.distance(p))
}

} // namespace BWSL
