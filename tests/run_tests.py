#!/usr/bin/env python3
from __future__ import annotations

import argparse
import difflib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

from engine_shaders import ENGINE_PASSES, engine_stages
from equivalence_common import compare_bytes, ordered_compute_outputs, raster_textures
from raster_reference import compare_raster_colors, raster_reference


RED = "\033[0;31m"
GREEN = "\033[0;32m"
YELLOW = "\033[1;33m"
BLUE = "\033[0;34m"
NC = "\033[0m"
DXC = os.environ.get("BWSL_DXC", "dxc")
HLSL_SPIRV_OPT = os.environ.get("BWSL_HLSL_SPIRV_OPT")
# --optimizations for the equivalence suite's compiles (see main).
EQUIVALENCE_OPTIMIZATIONS: str | None = None



INLINE_RETURN_TESTS = {
    "inline_return_jump",
    "inline_return_loop",
    "inline_return_nested_loops",
    "inline_return_nested_loops_skip_break",
    "inline_return_outer_skip_break",
    "inline_return_nested_if",
    "inline_return_range_loop",
    "inline_return_count_loop",
    "inline_return_loop_until",
    "inline_return_enum",
    "inline_return_struct",
}

INLINE_RETURN_JUMP_TESTS = {
    "inline_return_jump",
    "inline_return_nested_if",
    "inline_return_enum",
    "inline_return_struct",
}

INLINE_RETURN_LOOP_TESTS = {
    "inline_return_loop",
    "inline_return_nested_loops",
    "inline_return_nested_loops_skip_break",
    "inline_return_outer_skip_break",
    "inline_return_range_loop",
    "inline_return_count_loop",
    "inline_return_loop_until",
}

VARIANT_REFLECTION_TESTS = {
    "variants_basic": {
        "declared": {
            "skinning": ("bool", "false"),
            "lighting": ("LightingMode", "Forward"),
        },
        "implicit": {"has_normal"},
        "default_selected": {
            "skinning": "false",
            "lighting": "Forward",
            "has_normal": "true",
        },
        "override_selected": {
            "skinning": "true",
            "lighting": "Clustered",
            "has_normal": "true",
        },
        "override_args": ["-variant", "skinning=true", "-variant", "lighting=Clustered"],
        "illegal_args": ["-variant", "skinning=true", "-variant", "lighting=Unlit"],
        "illegal_error": "violates rule: conflict",
        "specialization": {
            "default": {
                "vert_metal_contains": ["float4(0.5, 0.0, 0.0, 1.0)"],
                "vert_metal_not_contains": ["float4(0.25, 0.0, 0.0, 1.0)"],
                "vert_hlsl_contains": ["float4(0.5f, 0.0f, 0.0f, 1.0f)"],
                "vert_hlsl_not_contains": ["float4(0.25f, 0.0f, 0.0f, 1.0f)"],
                "vert_ir_contains": ["Instructions: 3", "[0] = 0.5"],
                "vert_ir_not_contains": ["BRANCH", "[0] = 0.25"],
                # Constant propagation folds brightness (0.5 + 0.25) and blue
                # into the output, so the result shows which branches survived.
                "frag_ir_contains": [
                    "[  0] STORE_REG        r0           <- 0.5",
                    "<- (0.75, 0, 0.5, 1)",
                ],
                "frag_ir_not_contains": ["BRANCH"],
                "frag_spirv_contains": ["OpConstantComposite %v4float %float_0_75 %float_0 %float_0_5 %float_1"],
                "frag_spirv_not_contains": ["OpBranchConditional", "OpFAdd"],
            },
            "override": {
                "vert_metal_contains": ["float4(0.25, 0.0, 0.0, 1.0)"],
                "vert_metal_not_contains": ["float4(0.5, 0.0, 0.0, 1.0)"],
                "vert_hlsl_contains": ["float4(0.25f, 0.0f, 0.0f, 1.0f)"],
                "vert_hlsl_not_contains": ["float4(0.5f, 0.0f, 0.0f, 1.0f)"],
                "vert_ir_contains": ["Instructions: 3", "[0] = 0.25"],
                "vert_ir_not_contains": ["BRANCH", "[0] = 0.5"],
                "frag_ir_contains": [
                    "[  1] STORE_REG        r0           <- 0.75",
                    "<- (1, 0, 1, 1)",
                ],
                "frag_ir_not_contains": ["BRANCH"],
                "frag_spirv_contains": ["OpConstantComposite %v4float %float_1 %float_0 %float_1 %float_1"],
                "frag_spirv_not_contains": ["OpBranchConditional", "OpFAdd"],
            },
        },
    },
    "variants_module_enum": {
        "declared": {
            "mode": ("TestVariantEnums::Mode", "A"),
            "enabled": ("bool", "false"),
            "strict": ("bool", "false"),
        },
        "implicit": set(),
        "default_selected": {
            "mode": "A",
            "enabled": "false",
            "strict": "false",
        },
        "override_selected": {
            "mode": "B",
            "enabled": "true",
            "strict": "true",
        },
        "override_args": ["-variant", "mode=B", "-variant", "enabled=true", "-variant", "strict=true"],
        "illegal_args": ["-variant", "strict=true"],
        "illegal_error": "violates rule: require",
    },
    "variants_switch": {
        "declared": {
            "quality": ("Quality", "Medium"),
            "fast": ("bool", "false"),
        },
        "implicit": set(),
        "default_selected": {
            "quality": "Medium",
            "fast": "false",
        },
        "override_selected": {
            "quality": "High",
            "fast": "true",
        },
        "override_args": ["-variant", "quality=High", "-variant", "fast=true"],
        "illegal_args": ["-variant", "quality=Low", "-variant", "fast=true"],
        "illegal_error": "violates rule: conflict",
        "specialization": {
            "default": {
                "frag_metal_contains": ["float4(0.5, 0.0, 0.0, 1.0)"],
                "frag_metal_not_contains": ["float4(0.25, 0.0, 0.0, 1.0)", "float4(0.75, 0.0, 0.0, 1.0)", "float4(1.0, 0.0, 0.0, 1.0)"],
                "frag_hlsl_contains": ["float4(0.5f, 0.0f, 0.0f, 1.0f)"],
                "frag_hlsl_not_contains": ["float4(0.25f, 0.0f, 0.0f, 1.0f)", "float4(0.75f, 0.0f, 0.0f, 1.0f)", "float4(1.0f, 0.0f, 0.0f, 1.0f)"],
                "frag_ir_contains": ["[  1] STORE_REG        r0           <- 0.5"],
                "frag_ir_not_contains": ["SWITCH", "BRANCH", "0.25", "0.75"],
                "frag_spirv_contains": ["OpConstantComposite %v4float %float_0_5"],
                "frag_spirv_not_contains": ["OpSwitch", "OpBranchConditional", "%float_0_75", "%float_0_25"],
            },
            "override": {
                "frag_metal_contains": ["float4(1.0, 0.0, 0.0, 1.0)"],
                "frag_metal_not_contains": ["float4(0.25, 0.0, 0.0, 1.0)", "float4(0.5, 0.0, 0.0, 1.0)", "float4(0.75, 0.0, 0.0, 1.0)"],
                "frag_hlsl_contains": ["float4(1.0f, 0.0f, 0.0f, 1.0f)"],
                "frag_hlsl_not_contains": ["float4(0.25f, 0.0f, 0.0f, 1.0f)", "float4(0.5f, 0.0f, 0.0f, 1.0f)", "float4(0.75f, 0.0f, 0.0f, 1.0f)"],
                "frag_ir_contains": ["[  1] STORE_REG        r0           <- 1"],
                "frag_ir_not_contains": ["SWITCH", "BRANCH", "0.25", "0.5", "0.75"],
                "frag_spirv_contains": ["OpConstantComposite %v4float %float_1"],
                "frag_spirv_not_contains": ["OpSwitch", "OpBranchConditional", "%float_0_75", "%float_0_5", "%float_0_25"],
            },
        },
    },
}

VARIANT_ERROR_TESTS = {
    "duplicate_names.bwsl": "Variant already declared in this pipeline",
    "unknown_type.bwsl": "Variant type must be 'bool' or an enum type",
    "invalid_default.bwsl": "Variant default does not match declared type",
    "invalid_rule_ref.bwsl": "Variant rule left-hand side must be a compile-time boolean expression",
}

ERROR_CASE_TESTS = {
    "bounds_empty.bwsl": "@bounds leave no value possible",
    "bounds_missing_component.bwsl": "The type has no component z",
    "bounds_on_bool.bwsl": "@bounds applies to float, int and uint scalars and vectors",
    "bounds_on_struct_resource.bwsl": "put them on the fields of a struct or buffer element instead",
    "storage_unindexed_read.bwsl": "index resources.data to access an individual element",
    "storage_unindexed_field.bwsl": "index resources.data to access an individual element",
    "storage_unindexed_write.bwsl": "index the storage buffer before assigning an element",
    "storage_unindexed_field_write.bwsl": "index the storage buffer before assigning an element",
    "storage_unindexed_increment.bwsl": "index resources.data to access an individual element",
    "uniform_array_unindexed.bwsl": "index resources.data to access an individual element",
    "uniform_array_bounds.bwsl": "array index 3 is out of bounds for array of length 3",
    "uniform_array_negative.bwsl": "array index -1 is out of bounds for array of length 4",
    "texture_array_unindexed.bwsl": "texture array 'resources.textures' must be indexed",
    "texture_param_type_mismatch.bwsl": "no matching overload of 'sampleClamped'",
    "texture_array_index_out_of_bounds.bwsl": "index 4 is out of bounds for texture array",
    "texture_array_dynamic_outside_call.bwsl": "non-constant index can only be passed directly to a texture function",
    "texture_array_shared_sampler.bwsl": "can't share a sampler with other textures",
    "texture_array_slot_limit.bwsl": "each texture array element counts as one",
    "sampler_array.bwsl": "Arrays of sampler resources are not supported",
    "intrinsic_function_name.bwsl": "reserved for a built-in intrinsic",
    "intrinsic_module_function_name.bwsl": "reserved for a built-in intrinsic",
    "intrinsic_struct_method_name.bwsl": "reserved for a built-in intrinsic",
    "intrinsic_enum_method_name.bwsl": "reserved for a built-in intrinsic",
    "builtin_result_struct_redeclared.bwsl": "Struct name 'BwslFrexpResult' is reserved for a built-in type",
    "builtin_result_unknown_field.bwsl": "Unknown field 'fraction' on type 'BwslFrexpResult'",
    "attribute_capacity.bwsl": "supported limit of 16 attributes",
    "array_negative_remainder_index.bwsl": "out of bounds",
    'function_void_return_value.bwsl': 'Void function cannot return a value',
    'remaining_float_bitwise.bwsl': 'Bitwise operators require integer operands',
    'remaining_float_bitwise_not.bwsl': 'Bitwise operators require integer operands',
    'remaining_float_shift.bwsl': 'Bitwise operators require integer operands',
    "backend_spelling_alias_rejected.bwsl": "Unknown function 'mix'",
    "invalid_intrinsic_arity.bwsl": "'sin' accepts at most 1 arguments, got 2",
    "missing_semicolon.bwsl": "Expected ';' after expression",
    "unknown_module_import.bwsl": "Unknown module 'DoesNotExist'",
    "import_alias_conflict.bwsl": "Module alias 'Tools' conflicts",
    "using_without_import.bwsl": "Module 'Debug' must be imported before it can be used",
    "import_without_using_unqualified.bwsl": "Unknown function",
    "module_alias_scope_isolation.bwsl": "Unknown module 'M'",
    "submodule_duplicate_different_parent.bwsl": "Duplicate submodule declaration for 'DuplicateSubmoduleCrossParent'",
    "submodule_duplicate_same_parent.bwsl": "Duplicate submodule declaration for 'DuplicateSubmodule'",
    "submodule_extends_unknown_parent.bwsl": "Unknown parent module 'DoesNotExist'",
    "submodule_name_module_conflict.bwsl": "Submodule name 'ExistingModuleName' conflicts with an existing module",
    "submodule_name_not_importable.bwsl": "Unknown module 'SubmoduleParentExtra'",
    "type_alias_unknown_target.bwsl": "Unknown type 'DoesNotExist::Thing' in using alias",
    "type_alias_conflict.bwsl": "Type alias 'Material' conflicts",
    "type_alias_scope_isolation.bwsl": "Unknown type 'Material' in using alias",
    "workgroup_id_wrong_stage.bwsl": "input.workgroup_id is only available in compute shaders",
    "input_attribute_in_vertex_stage.bwsl": "input.position is not available in vertex shaders - use attributes.position",
    "varying_read_never_written.bwsl": "varying 'tint' is read in the fragment stage but never written by the vertex stage",
    "local_id_wrong_stage.bwsl": "input.local_id is only available in compute shaders",
    "matrix_alias_rejected.bwsl": "Matrix aliases float2x2/float3x3/float4x4 are not supported",
    "dereference_literal.bwsl": "dereference (`^` postfix) applied to a non-pointer value",
    "dereference_scalar_store.bwsl": "cannot store through a non-pointer value",
    "dereference_literal_store.bwsl": "cannot store through a non-pointer value",
    "dereference_whole_array.bwsl": "dereference (`^` postfix) applied to a non-pointer value",
    "pointer_store_mismatched_vector.bwsl": "cannot implicitly convert float3 to float2",
    "pointer_store_pointer.bwsl": "cannot store a pointer through another pointer",
    "pointer_bad_init.bwsl": "pointer must point to float, but the assigned pointer points to uint",
    "pointer_bad_rebind.bwsl": "pointer must point to uint, but the assigned pointer points to float",
    "pointer_deferred_wrong_type.bwsl": "pointer must point to float, but the assigned pointer points to uint",
    "pointer_rebind_nonpointer.bwsl": "a pointer variable requires a pointer value",
    "pointer_init_scalar.bwsl": "a pointer variable requires a pointer value",
    "pointer_init_value_with_address.bwsl": "cannot assign a pointer to a value variable",
    "pointer_bad_struct_binding.bwsl": "pointer must point to Second, but the assigned pointer points to First",
    "dereference_non_pointer.bwsl": "dereference (`^` postfix) applied to a non-pointer value",
    "pointer_in_ternary.bwsl": "ternary expression with pointer operands is not supported",
    "recursion_not_supported.bwsl": "recursion is not supported",
    "const_redeclared.bwsl": "Variable already declared in this scope",
    "compute_with_vertex_stage.bwsl": "Compute passes cannot include vertex/fragment stages",
    "duplicate_compute_block.bwsl": "Only one compute block is allowed per pass",
    "array_size_overflow.bwsl": "Invalid array size. Max 256k elements",
    "eval_if_runtime_data.bwsl": "Eval if condition must be a compile-time value",
    "eval_collection_scalar.bwsl": "Eval collection must be a named fixed-size array",
    "eval_collection_type.bwsl": "collection iterator must match the element type",
    "eval_collection_runtime.bwsl": "Compile-time assignment value is not a compile-time value",
    "eval_collection_initializer.bwsl": "collection iterator must match the element type",
    "eval_update_bounds.bwsl": "Compile-time index is out of bounds",
    "eval_update_negative.bwsl": "Compile-time index is out of bounds",
    "eval_update_float.bwsl": "A compile-time index must be an int or uint scalar",
    "eval_update_type.bwsl": "Type mismatch in compile-time assignment",
    "eval_update_runtime.bwsl": "A compile-time vector store requires a compile-time index",
    "eval_update_condition.bwsl": "An update to an eval variable requires a compile-time condition",
    "eval_update_if.bwsl": "An update to an eval variable requires a compile-time condition",
    "eval_update_else.bwsl": "An update to an eval variable requires a compile-time condition",
    "eval_update_loop.bwsl": "Cannot update an outer eval variable in a runtime loop",
    "eval_update_while.bwsl": "Cannot update an outer eval variable in a runtime loop",
    "eval_update_range.bwsl": "Cannot update an outer eval variable in a runtime loop",
    "eval_update_until.bwsl": "Cannot update an outer eval variable in a runtime loop",
    "eval_subscript_negative.bwsl": "Compile-time index is out of bounds",
    "eval_subscript_inner.bwsl": "Compile-time index is out of bounds",
    "eval_subscript_rank.bwsl": "Compile-time array access requires one index per dimension",
    "eval_subscript_float.bwsl": "A compile-time index must be an int or uint scalar",
    "eval_subscript_vector.bwsl": "Compile-time index is out of bounds",
    "eval_subscript_whole.bwsl": "An eval array must be indexed",
    "eval_subscript_runtime.bwsl": "An eval array requires compile-time indices",
    "eval_for_runtime_bound.bwsl": "Eval for range bounds must be compile-time values",
    "eval_loop_until_runtime_data.bwsl": "Eval loop until condition must be a compile-time value",
    "eval_function_break_caller.bwsl": "break outside a loop in an eval function",
    "eval_function_skip_caller.bwsl": "skip outside a loop in an eval function",
    "eval_while_bad_condition_type.bwsl": "Eval while condition must resolve to bool, int, uint, or float",
    "eval_while_iteration_limit.bwsl": "Eval while exceeded iteration limit",
    "eval_while_runtime_data.bwsl": "Eval while condition must be a compile-time value",
    "interpolation_decorator_builtin_output.bwsl": "interpolation decorators can only be used on vertex-to-fragment varyings",
    "interpolation_decorator_conflict.bwsl": "conflicting interpolation decorators for varying",
    "interpolation_decorator_non_output.bwsl": "@flat, @noperspective and @centroid can only decorate output assignments",
    "interpolation_decorator_noperspective_int.bwsl": "@noperspective can only be used on floating-point varyings",
    "interpolation_decorator_stack_conflict.bwsl": "Conflicting interpolation decorators on output assignment",
    "interpolation_decorator_centroid_flat.bwsl": "@centroid cannot be combined with @flat",
    "interpolation_decorator_centroid_builtin_output.bwsl": "interpolation decorators can only be used on vertex-to-fragment varyings",
    "interpolation_decorator_centroid_conflict.bwsl": "conflicting interpolation decorators for varying",
    "interpolation_decorator_centroid_flat_conflict.bwsl": "conflicting interpolation decorators for varying",
    "interpolation_decorator_centroid_int.bwsl": "@centroid can only be used on floating-point varyings",
    "undeclared_fragment_output.bwsl": "fragment output 'bloom' is not declared",
    "attributes_used_as_value.bwsl": "'attributes' cannot be used as a value",
    "missing_variable.bwsl": "Unknown identifier 'i_position'",
    "module_inside_pipeline.bwsl": "Module declarations must be declared at file scope",
    "reserved_stdlib_module_name.bwsl": "Module name 'Math' is reserved by the embedded standard library",
    "reserved_stdlib_module_import_conflict.bwsl": "cannot be overridden or imported with an alias",
    "pass_block_bare_body.bwsl": "Expected 'pass' block in pass_block function",
    "pass_block_caller_override.bwsl": "Expected 'use attributes', 'use resources', or 'variants' in pass_block mapping",
    "pass_block_invalid_variant_rhs.bwsl": "pass_block variant mapping target must be a declared pipeline variant",
    "pass_block_missing_mapping.bwsl": "pass_block attribute mappings are required for module pass attributes",
    "pass_block_resource_type_mismatch.bwsl": "pass_block resource mapping type mismatch",
    "pass_block_runtime_arg.bwsl": "pass_block function arguments must be compile-time constants",
    "pass_block_argument_type.bwsl": "No matching pass_block overload for argument types",
    "pass_block_ternary_instantiation.bwsl": "pass_block instantiation must use a direct function call",
    "pass_block_type_mismatch.bwsl": "pass_block attribute mapping type mismatch",
    "pass_block_variant_type_mismatch.bwsl": "pass_block variant mapping type mismatch",
    "struct_method_unknown.bwsl": "Unknown method",
    "struct_method_duplicate_const.bwsl": "Struct method overload already declared",
    "struct_method_const_parent.bwsl": "cannot call non-const struct method on const receiver",
    "struct_method_const_child.bwsl": "cannot call non-const struct method on const receiver",
    "struct_method_buffer_address.bwsl": "a pointer variable can't point to a resource",
    "struct_method_uniform_field.bwsl": "cannot call non-const struct method on const receiver",
    "struct_method_uniform_array.bwsl": "cannot call non-const struct method on const receiver",
    "struct_method_pointer_receiver.bwsl": "dereference a pointer before calling a method",
    "struct_method_nonconst_on_const.bwsl": "cannot call non-const struct method on const receiver",
    "struct_method_assign_in_const.bwsl": "cannot assign to receiver field inside const method",
    "struct_method_implicit_array_in_const.bwsl": "cannot assign to receiver field inside const method",
    "struct_method_implicit_swizzle_in_const.bwsl": "cannot assign to receiver field inside const method",
    "attributes_first_not_position.bwsl": "First attribute must be 'position'",
    "compute_pass_use_attributes.bwsl": "Compute passes cannot use attributes",
    "use_unknown_attribute.bwsl": "Unknown attribute in 'use attributes'",
    "use_unknown_resource.bwsl": "Unknown resource in 'use resources'",
    "duplicate_fragment_output_name.bwsl": "Duplicate fragment output name",
    "duplicate_fragment_output_location.bwsl": "Duplicate fragment output location",
    "min_max_too_many_arguments.bwsl": "'max' accepts at most 16 arguments, got 17",
    "min_max_mixed_argument_types.bwsl": "'min' argument 3 is INT, but argument 1 is FLOAT",
    "select_condition_not_bool.bwsl": "'select' condition (argument 3) is float, but must be bool",
    "select_value_types_differ.bwsl": "'select' arguments 1 and 2 must have the same type, but they are float and uint",
    "select_condition_width_mismatch.bwsl": "'select' condition is bool3, but the values are float2",
    "select_struct_types_differ.bwsl": "'select' arguments 1 and 2 must have the same type, but they are Light and Fog",
    "gl_name_sampler_vs_texture.bwsl": "GL name 't_atlas' of sampler 't_atlas' collides with texture 'atlas'",
    "gl_name_struct_vs_attribute.bwsl": "GL name 'a_position' of struct 'a_position' collides with attribute 'position'",
    "gl_name_varying_vs_struct.bwsl": "GL name 'v_uv' of varying 'uv' collides with struct 'v_uv'",
    "gl_name_varying_truncated.bwsl": "varying names must differ within their first 31 characters",
    "outputs_declares_depth.bwsl": "output.depth is a builtin depth output and is not declared in outputs",
    "intrinsic_too_few_args.bwsl": "'clamp' requires at least 3 arguments, got 2",
    "workgroup_size_zero.bwsl": "Workgroup size components must be greater than 0",
    "workgroup_size_too_large.bwsl": "Workgroup size exceeds maximum (1024 invocations)",
    "shared_array_initializer.bwsl": "Shared arrays cannot have initializers",
    "shared_non_array.bwsl": "shared variables must be declared as arrays",
    "barrier_in_fragment.bwsl": "barrier intrinsics are only available in compute shaders",
    "module_const_not_constant.bwsl": "Module constant initializers must be built from literals and other constants",
    "module_const_type_mismatch.bwsl": "Module constant 'TINT' is declared float3 but its initializer is float2",
    "eval_for_step_zero.bwsl": "Eval for step must not be zero",
    "range_float_start.bwsl": "range start must be an integer",
    "range_bool_end.bwsl": "range end must be an integer",
    "range_vector_end.bwsl": "range end must be an integer",
    "range_float_step.bwsl": "range step must be an integer",
    "range_pointer_iterator.bwsl": "A range iterator must be an uninitialized integer name",
    "eval_infinite_loop.bwsl": "Infinite eval loops require an until condition",
    "array_of_pointers.bwsl": "Arrays of pointers are not supported",
    "array_of_const_pointers.bwsl": "Arrays of pointers are not supported",
    "array_of_struct_pointers.bwsl": "Arrays of pointers are not supported",
    "array_unindexed_member.bwsl": "Index the array before accessing member 'value'",
    "array_partial_member.bwsl": "Index the array before accessing member 'value'",
    "array_element_unknown_length.bwsl": "Unknown field 'length' on type 'Cell'",
    "const_array_struct_write.bwsl": "Cannot assign to const variable 'cells'",
    "const_array_struct_address.bwsl": "Cannot assign to const variable 'cells'",
    "const_array_struct_method.bwsl": "cannot call non-const struct method on const receiver",
    "const_array_struct_empty.bwsl": "const arrays must be initialized",
    "const_array_struct_partial.bwsl": "const array initializer must provide exactly one value per element",
    "array_size_zero.bwsl": "Invalid array size. Max 256k elements",
    "array_postfix_declarator.bwsl": "Array size must follow the type",
    "imported_module_diagnostic_file.bwsl": "Array size must follow the field type",
    "attribute_unknown_decorator.bwsl": "Unknown decorator",
    "bounds_twice_attribute.bwsl": "A declaration takes one @bounds",
    "bounds_twice_field.bwsl": "A declaration takes one @bounds",
    "bounds_twice_resource.bwsl": "A declaration takes one @bounds",
    "bounds_twice_past_clause_limit.bwsl": "A declaration takes one @bounds",
    "branch_hint_not_if.bwsl": "@branch and @flatten can only decorate if statements",
    "duplicate_outputs_block.bwsl": "Only one outputs block is allowed per pass",
    "duplicate_resources_block.bwsl": "Only one resources block is allowed per pipeline",
    "duplicate_module_name.bwsl": "Duplicate module declaration for 'DuplicateModuleName'",
    "num_workgroups_wrong_stage.bwsl": "input.num_workgroups is only available in compute shaders",
    "vertex_function_wrong_block.bwsl": "Expected 'vertex' block in vertex_function",
    "use_before_declaration.bwsl": "Unknown identifier 'lateVar'",
    "unknown_function_call.bwsl": "Unknown function 'notAFunction'",
    "mutual_recursion.bwsl": "recursion is not supported",
    "derivative_in_vertex_stage.bwsl": "ddx() computes screen-space derivatives, which are only available in fragment shaders, not vertex shaders",
    "derivative_in_compute_stage.bwsl": "fwidth() computes screen-space derivatives, which are only available in fragment shaders, not compute shaders",
    "derivative_in_helper_called_from_vertex.bwsl": "ddy() computes screen-space derivatives, which are only available in fragment shaders, not vertex shaders",
    "pipeline_scope_mutable_var.bwsl": "Expected 'import', 'using', 'attributes', 'resources'",
    "keyword_as_variable_name.bwsl": "'pass' is a keyword and cannot be used as a variable name",
    "overload_no_viable_match.bwsl": "no matching overload of 'pickone'",
    "swizzle_component_out_of_range.bwsl": "component 'z' ('b') is out of range for FLOAT2, which has 2 components",
    "swizzle_out_of_range_expression.bwsl": "component 'z' ('b') is out of range for FLOAT2, which has 2 components",
    "swizzle_store_out_of_range.bwsl": "component 'z' ('b') is out of range for FLOAT2, which has 2 components",
    "ternary_branch_type_mismatch.bwsl": "ternary arms have different types (float3 and float2)",
    "bool_assigned_to_float.bwsl": "cannot implicitly convert bool to float; convert with float(value)",
    "bool_stored_to_int_buffer.bwsl": "cannot implicitly convert bool to int; convert with int(value)",
    "int_assigned_to_bool.bwsl": "cannot implicitly convert int to bool; compare instead, such as value != 0",
    "unknown_struct_field.bwsl": "Unknown field 'missing'",
    "shared_in_fragment.bwsl": "shared variables are only allowed in compute shaders",
    "struct_unknown_field_type.bwsl": "Unknown field type 'Missing'",
    "unknown_enum_variant.bwsl": "Unknown enum variant 'Missing'",
    "array_size_negative.bwsl": "Expected array size",
    "discard_in_vertex.bwsl": "discard is only available in fragment shaders",
    "discard_in_compute_helper.bwsl": "discard is only available in fragment shaders",
    "switch_on_float.bwsl": "switch selector must be an int, uint or enum value, got float",
    "switch_on_runtime_bool.bwsl": "switch selector must be an int, uint or enum value, got bool",
    "switch_duplicate_bool.bwsl": "Duplicate switch case value",
    "switch_duplicate_constant.bwsl": "Duplicate switch case value",
    "switch_duplicate_eval.bwsl": "Duplicate switch case value",
    "switch_eval_write.bwsl": "An update to an eval variable requires a compile-time condition",
    "switch_eval_after_break.bwsl": "An update to an eval variable requires a compile-time condition",
    "switch_eval_loop_exit.bwsl": "Exiting an eval loop requires a compile-time condition",
    "switch_eval_label_update.bwsl": "switch case values must be compile-time constants",
    "switch_eval_fn_duplicate.bwsl": "Duplicate switch case value",
    "switch_eval_fn_float.bwsl": "Eval switch selector must be a compile-time integer",
    "switch_duplicate_unselected.bwsl": "Duplicate switch case value",
    "switch_eval_runtime_condition.bwsl": "Eval if condition must be a compile-time value",
    "switch_eval_default_type.bwsl": "Type mismatch in compile-time declaration",
    "switch_runtime_label.bwsl": "switch case values must be compile-time constants",
    "switch_float_expression.bwsl": "switch case values must be int, uint or enum constants, got float",
    "switch_case_float_label.bwsl": "switch case values must be int, uint or enum constants, got float",
    "switch_case_negative_float_label.bwsl": "switch case values must be int, uint or enum constants, got float",
    "variant_switch_duplicate_match.bwsl": "Duplicate switch case value",
    "user_function_wrong_arg_count.bwsl": "'double' expects 1 argument, got 2",
    "struct_as_varying.bwsl": "varyings must be numeric scalars or vectors",
    "assign_to_input.bwsl": "cannot assign to input.* - stage inputs are read-only",
    "vector_narrow_assign.bwsl": "cannot implicitly convert int3 to int2; vector widths must match, use a swizzle such as .xy to narrow",
    "texture_size_volume_into_int2.bwsl": "cannot implicitly convert int3 to int2; vector widths must match, use a swizzle such as .xy to narrow",
    "vector_narrow_reassign.bwsl": "cannot implicitly convert int3 to int2; vector widths must match, use a swizzle such as .xy to narrow",
    "vector_widen_assign.bwsl": "cannot implicitly convert int2 to int3; vector widths must match, use a constructor such as int3(value, ...) to widen",
    "vector_component_type_assign.bwsl": "cannot implicitly convert int3 to float3; vector component types must match, convert with float3(...)",
    "vector_to_scalar_assign.bwsl": "cannot implicitly convert int3 to int; select a component such as .x",
    "vector_scalar_splat_assign.bwsl": "cannot implicitly convert float to float2; use float2(value) to splat a scalar",
    "vector_swizzle_store_width.bwsl": "cannot implicitly convert int3 to int2; vector widths must match, use a swizzle such as .xy to narrow",
    "vector_struct_field_width.bwsl": "cannot implicitly convert int3 to int2; vector widths must match, use a swizzle such as .xy to narrow",
    "vector_array_element_width.bwsl": "cannot implicitly convert int3 to int2; vector widths must match, use a swizzle such as .xy to narrow",
    "vector_array_initializer_width.bwsl": "cannot implicitly convert int3 to int2; vector widths must match, use a swizzle such as .xy to narrow",
    "vector_return_width.bwsl": "cannot implicitly convert int3 to int2; vector widths must match, use a swizzle such as .xy to narrow",
    "vector_int_float_operand.bwsl": "incompatible component types in binary expression (int2 and float)",
    "vector_component_mismatch.bwsl": "incompatible component types in binary expression (float2 and int2)",
    "vector_binary_width.bwsl": "vector operands have different widths (int2 and int3); use a swizzle or constructor to match them",
    "assign_to_attribute.bwsl": "cannot assign to attributes.* - vertex attributes are read-only",
    "fragment_reads_attribute.bwsl": "Vertex attributes cannot be read in a fragment stage",
    "varying_type_conflict.bwsl": "conflicting types for stage output 'uv': first assigned as float2, now assigned float3",
    "sample_implicit_lod_vertex.bwsl": "sample() uses implicit derivatives and is not available in vertex shaders",
    "sample_implicit_lod_compute.bwsl": "sample() uses implicit derivatives and is not available in compute shaders; use sample_lod() with an explicit LOD",
    "sample_offset_implicit_lod_compute.bwsl": "sample_offset() uses implicit derivatives and is not available in compute shaders; use sample_lod_offset() with an explicit LOD",
    "sample_in_helper_called_from_compute.bwsl": "sample() uses implicit derivatives and is not available in compute shaders",
    "sample_texture_array_in_helper_called_from_compute.bwsl": "sample() uses implicit derivatives and is not available in compute shaders",
    "vec_compare_to_scalar_bool.bwsl": "cannot assign a vector comparison result to a scalar bool",
    "pointer_param_buffer_argument.bwsl": "pointer argument 1 of 'accumulate' points to a resource, stage input or output, or shared memory",
    "pointer_param_forwarded_output.bwsl": "pointer argument 1 of 'brighten' points to a resource, stage input or output, or shared memory",
    "pointer_param_value_argument.bwsl": "argument 1 of 'bump' must be a pointer (float^)",
    "pointer_param_pointer_to_value.bwsl": "argument 1 of 'half' takes a value of type float, not a pointer",
    "pointer_param_pointee_mismatch.bwsl": "argument 1 of 'bump' must point to float, but the pointer passed points to int",
    "pointer_param_vector_component.bwsl": "pointer argument 1 of 'bump' points to a temporary copy",
    "pointer_param_builtin_argument.bwsl": "argument 1 of 'abs' is a pointer, but 'abs' takes values",
    "pointer_param_eval_function.bwsl": "Compile-time (eval) functions cannot take pointer parameters",
    "pointer_return_type.bwsl": "Functions cannot return pointers",
    "pointer_param_rebound_in_branch.bwsl": "pointer argument 1 of 'bump' points to a temporary copy",
    "pointer_param_loop_carried.bwsl": "pointer argument 1 of 'bump' points to a temporary copy",
    "swizzle_too_long.bwsl": "invalid swizzle - swizzles use 1-4 components",
    "swizzle_mixed_sets.bwsl": "invalid swizzle - swizzles use 1-4 components",
    "swizzle_duplicate_write.bwsl": "swizzle assignment target has duplicate components",
    "duplicate_enum_member.bwsl": "Duplicate enum member name",
    "duplicate_struct_field.bwsl": "Duplicate struct field name",
    "enum_duplicate_value.bwsl": "Enum members 'A' and 'C' both have the value 1",
    "enum_implicit_value_overflow.bwsl": "Enum member 'Past' follows the largest uint value",
    "enum_underlying_type_64bit.bwsl": "An enum's underlying type is int or uint",
    "enum_negative_value_in_uint.bwsl": "Enum member 'A' is -2, which isn't a uint value",
    "enum_value_past_int.bwsl": "Enum member 'A' is 2147483648, which isn't an int value",
    "duplicate_pass_name.bwsl": 'Duplicate pass name "Main" in pipeline (the first pass "Main" is on line 7)',
    "use_attributes_duplicate.bwsl": "Duplicate attribute in 'use attributes'",
    "duplicate_function_params.bwsl": "Duplicate parameter name in function declaration",
    "vec_ctor_arity.bwsl": "vector constructor expects 4 components, got 3",
    "enum_method_constant_receiver.bwsl": "method calls require a struct or enum receiver",
    "enum_method_number_receiver.bwsl": "method calls require a struct or enum receiver",
    "call_result_void_local.bwsl": "a void call cannot be used as a value",
    "call_result_void_constructor.bwsl": "a void call cannot be used as a value",
    "call_result_void_argument.bwsl": "a void call cannot be used as a value",
    "call_result_void_binary.bwsl": "a void call cannot be used as a value",
    "call_result_void_return.bwsl": "a void call cannot be used as a value",
    "call_result_void_barrier.bwsl": "a void call cannot be used as a value",
    "call_result_void_arm.bwsl": "a void call cannot be used as a value",
    "call_result_void_enum_method.bwsl": "a void call cannot be used as a value",
    "call_result_void_struct_method.bwsl": "a void call cannot be used as a value",
    "call_result_struct_missing_return.bwsl": "Non-void function must return a value",
    "call_result_struct_void_return.bwsl": "Void function cannot return a value",
    "enum_method_array_receiver.bwsl": "a method needs a single receiver",
    "enum_method_arity.bwsl": "no matching enum method overload",
    "enum_method_type.bwsl": "no matching enum method overload",
    "enum_method_unknown.bwsl": "unknown method on enum receiver",
    "enum_method_duplicate.bwsl": "Enum method overload already declared",
    "enum_method_missing_return.bwsl": "Non-void function must return a value",
    "enum_method_incomplete.bwsl": "Pattern function must cover every enum variant",
    "enum_method_bindings.bwsl": "Pattern binding count does not match enum variant payload",
    "enum_method_recursion.bwsl": "recursion is not supported",
    "enum_payload_arity.bwsl": "enum variant constructor expects 1 argument(s), got 2",
    "const_reassign.bwsl": "cannot assign to a compile-time constant",
    "inline_break_outside_loop.bwsl": "'break' outside of a loop or switch",
    "inline_skip_outside_loop.bwsl": "'skip' outside of a loop",
    "break_outside_loop.bwsl": "'break' outside of a loop or switch",
    "collection_scalar.bwsl": "a collection loop requires a fixed-size array",
    "collection_implicit_scalar.bwsl": "a collection loop requires a fixed-size array",
    "collection_nonarray.bwsl": "a collection loop requires a fixed-size array",
    "collection_iterator_name.bwsl": "Expected a collection iterator name",
    "collection_iterator_type.bwsl": "a collection iterator must match the element type",
    "collection_iterator_init.bwsl": "a collection iterator must match the element type",
    "generic_fixed_argument.bwsl": "Argument 2 does not match 'float'",
    "generic_fixed_pointer.bwsl": "argument 2 of 'pick' must point to float",
    "generic_repeated_argument.bwsl": "arguments 1 and 2 of 'pick' must agree on the type of 'Num'",
    "generic_repeated_pointer.bwsl": "arguments 1 and 2 of 'pick' must agree on the type of 'Num'",
    "generic_unbound_result.bwsl": "A constrained return type must match a parameter constraint",
    "loop_count_float.bwsl": "a loop count must be an int or uint scalar",
    "loop_count_bool.bwsl": "a loop count must be an int or uint scalar",
    "loop_count_vector.bwsl": "a loop count must be an int or uint scalar",
    "loop_until_vector.bwsl": "an until condition must be a scalar",
    "grid_row.bwsl": "array index 2 is out of bounds for array of length 2",
    "grid_column.bwsl": "array index 3 is out of bounds for array of length 3",
    "grid_folded_column.bwsl": "array index 3 is out of bounds for array of length 3",
    "grid_negative_column.bwsl": "array index -1 is out of bounds for array of length 3",
    "grid_address.bwsl": "array index -2 is out of bounds for array of length 3",
    "grid_module_column.bwsl": "array index 3 is out of bounds for array of length 3",
    "grid_module_partial.bwsl": "expected one index for each array dimension",
    "grid_parameter.bwsl": "array index 3 is out of bounds for array of length 3",
    "grid_shared.bwsl": "array index 3 is out of bounds for array of length 3",
    "grid_partial.bwsl": "expected one index for each array dimension",
    "grid_partial_store.bwsl": "expected one index for each array dimension",
    "grid_scalar.bwsl": "cannot index a scalar value",
    "grid_index_bool.bwsl": "an index must be an int or uint scalar",
    "grid_index_float.bwsl": "an index must be an int or uint scalar",
    "grid_index_vector.bwsl": "an index must be an int or uint scalar",
    "grid_third_axis.bwsl": "array index 4 is out of bounds for array of length 4",
    "indexed_store_component_vector.bwsl": "cannot implicitly convert float2 to float",
    "indexed_store_component_bool.bwsl": "cannot implicitly convert int to bool",
    "indexed_store_component_array.bwsl": "cannot implicitly convert int2 to float",
    "indexed_store_column_scalar.bwsl": "cannot implicitly convert float to float2",
    "indexed_store_column_width.bwsl": "cannot implicitly convert float3 to float2",
    "indexed_store_shared_vector.bwsl": "cannot implicitly convert float to float2",
    "indexed_store_shared_bool.bwsl": "cannot implicitly convert bool to float",
    "indexed_store_struct_field.bwsl": "cannot implicitly convert bool to float",
    "array_index_out_of_bounds.bwsl": "is out of bounds for array of length",
    "trailing_comma_missing_element.bwsl": "Expected expression",
    "pattern_function_after_default.bwsl": "Pattern arms after default are unreachable",
    "pattern_function_bindings.bwsl": "Pattern binding count does not match enum variant payload",
    "pattern_function_duplicate.bwsl": "Duplicate enum variant in pattern arms",
    "pattern_function_incomplete.bwsl": "Pattern function must cover every enum variant or provide default",
    "pattern_function_missing_return.bwsl": "Pattern arm must return a value on every path",
    "pattern_function_unknown.bwsl": "Unknown enum variant in pattern arm",
    "eval_assignment_int_float.bwsl": "Type mismatch in compile-time assignment",
    "eval_assignment_int_bool.bwsl": "Type mismatch in compile-time assignment",
    "eval_assignment_uint_negative.bwsl": "Type mismatch in compile-time assignment",
    "eval_assignment_uint_float.bwsl": "Type mismatch in compile-time assignment",
    "eval_assignment_bool_int.bwsl": "Type mismatch in compile-time assignment",
    "eval_assignment_int_overflow.bwsl": "Type mismatch in compile-time assignment",
    "eval_assignment_vector_width.bwsl": "Type mismatch in compile-time assignment",
    "eval_assignment_vector_component_type.bwsl": "Type mismatch in compile-time assignment",
    "eval_function_recursion.bwsl": "Eval function call depth exceeded",
    "eval_function_missing_return.bwsl": "Non-void function must return a value on every reachable path",
    "eval_function_return_type.bwsl": "Type mismatch in eval function return",
    "eval_runtime_shadow.bwsl": "Compile-time declaration initializer is not a compile-time value",
    "shader_function_missing_arguments.bwsl": "Not enough arguments for shader function call",
    "shader_function_zero_parameters.bwsl": "Too many arguments for shader function call",
    "shader_function_excess_arguments.bwsl": "Too many arguments for shader function call",
    "shader_function_ambiguous.bwsl": "Ambiguous shader function call",
    "shader_function_argument_type.bwsl": "No matching shader function overload for argument types",
    "shader_function_pointer_argument.bwsl": "No matching shader function overload for argument types",
    "shader_function_runtime_argument.bwsl": "arguments must be compile-time constants",
    "eval_vector_swizzle_store_duplicate.bwsl": "Invalid compile-time swizzle assignment",
    "eval_vector_width_mismatch.bwsl": "Compile-time assignment value is not a compile-time value",
    "pipeline_const_eval_call_runtime_arg.bwsl": "Pipeline constant 'AREA' calls eval function 'circleArea' with arguments that are not compile-time values",
    "eval_vector_constructor_empty.bwsl": "Compile-time declaration initializer is not a compile-time value",
    "eval_vector_constructor_few.bwsl": "Compile-time declaration initializer is not a compile-time value",
    "eval_vector_constructor_many.bwsl": "Compile-time declaration initializer is not a compile-time value",
    "eval_vector_constructor_short_vector.bwsl": "Compile-time declaration initializer is not a compile-time value",
    "if_struct_condition.bwsl": "condition requires a bool, int, uint or float scalar",
    "while_bool_vector_condition.bwsl": "condition requires a bool, int, uint or float scalar",
    "for_pointer_condition.bwsl": "condition requires a bool, int, uint or float scalar",
    "logical_not_matrix.bwsl": "condition requires a bool, int, uint or float scalar",
    "logical_vector_scalar.bwsl": "vector logical operators require matching boolean vectors",
    "logical_scalar_vector.bwsl": "condition requires a bool, int, uint or float scalar",
    "bool_vector_negation.bwsl": "unary minus requires a numeric value",
    "bool_arithmetic.bwsl": "boolean values support logical operators and equality",
    "bool_ordering.bwsl": "boolean values support logical operators and equality",
    "bool_mixed_equality.bwsl": "boolean values support logical operators and equality",
    "ternary_numeric_vector.bwsl": "condition requires a bool, int, uint or float scalar",
    "ternary_mask_scalar.bwsl": "a boolean vector condition must match the width",
    "ternary_mask_width.bwsl": "a boolean vector condition must match the width",
    "ternary_mask_mixed_type.bwsl": "ternary arms have different types (int2 and float2)",
    "ternary_mask_struct_field.bwsl": "a boolean vector condition must match the width",
    "increment_boolean.bwsl": "increment and decrement require a numeric scalar or vector",
    "increment_bool_vector.bwsl": "increment and decrement require a numeric scalar or vector",
    "increment_matrix.bwsl": "increment and decrement require a numeric scalar or vector",
    "increment_pointer.bwsl": "increment and decrement require a numeric scalar or vector",
    "increment_struct.bwsl": "increment and decrement require a numeric scalar or vector",
    "function_missing_return.bwsl": "Non-void function must return a value on every reachable path",
    "function_bare_return.bwsl": "Non-void function must return a value on every reachable path",
    "function_conditional_bare_return.bwsl": "Non-void function must return a value on every reachable path",
    "function_switch_missing_return.bwsl": "Non-void function must return a value on every reachable path",
    "matrix_size_add.bwsl": "matrix operands must have the same dimensions",
    "matrix_size_product.bwsl": "matrix operands must have the same dimensions",
    "matrix_vector_wide_right.bwsl": "vector is wider than the matrix",
    "matrix_vector_wide_left.bwsl": "vector is wider than the matrix",
    "matrix_integer_vector.bwsl": "matrix multiplication requires a numeric scalar, float vector or matrix",
    "matrix_vector_subtraction.bwsl": "element-wise matrix arithmetic requires a scalar or matching matrix",
    "matrix_compare.bwsl": "matrices support only +, -, * and /",
    "matrix_modulo.bwsl": "matrices support only +, -, * and /",
    "matrix_as_scalar.bwsl": "cannot implicitly convert mat3 to float",
    "matrix_as_column.bwsl": "cannot implicitly convert mat2 to float2",
    "matrix_constructor_partial_args.bwsl": "matrix constructor requires one scalar, one matrix, exact column vectors, or exactly rows*columns scalar arguments",
    "vector_constructor_matrix.bwsl": "vector constructor requires numeric or bool components",
    "vector_constructor_mixed_matrix.bwsl": "vector constructor requires numeric or bool components",
    "vector_constructor_texture.bwsl": "vector constructor requires numeric or bool components",
    "scalar_constructor_empty.bwsl": "a scalar constructor requires exactly one argument",
    "scalar_constructor_excess.bwsl": "a scalar constructor requires exactly one argument",
    "scalar_constructor_vector.bwsl": "a scalar constructor requires a bool, int, uint or float value",
    "scalar_constructor_matrix.bwsl": "a scalar constructor requires a bool, int, uint or float value",
    "scalar_constructor_mask.bwsl": "a scalar constructor requires a bool, int, uint or float value",
    "matrix_constructor_excess_args.bwsl": "matrix constructor requires one scalar, one matrix, exact column vectors, or exactly rows*columns scalar arguments",
    "matrix_constructor_wrong_column_width.bwsl": "matrix constructor requires one scalar, one matrix, exact column vectors, or exactly rows*columns scalar arguments",
    "remaining_const_postfix.bwsl": "const",
    "remaining_const_prefix.bwsl": "const",
    "remaining_const_member.bwsl": "const",
    "remaining_const_swizzle.bwsl": "const",
    "remaining_const_nested_member.bwsl": "const",
    "remaining_const_member_address.bwsl": "const",
    "remaining_expression_assign.bwsl": "Invalid assignment target",
    "remaining_call_assign.bwsl": "Invalid assignment target",
    "remaining_call_member_assign.bwsl": "Invalid assignment target",
    "remaining_literal_postfix.bwsl": "Invalid assignment target",
    "remaining_expression_prefix.bwsl": "Invalid assignment target",
    "remaining_literal_address.bwsl": "Invalid assignment target",
    "remaining_array_fraction.bwsl": "Array size must be an integer literal",
    "remaining_array_scientific.bwsl": "Array size must be an integer literal",
    "remaining_array_float_spelling.bwsl": "Array size must be an integer literal",
    "remaining_array_huge.bwsl": "Array size must be an integer literal",
    "remaining_hex_empty.bwsl": "Invalid or out-of-range 32-bit integer literal",
    "remaining_binary_empty.bwsl": "Invalid or out-of-range 32-bit integer literal",
    "remaining_binary_invalid.bwsl": "Invalid or out-of-range 32-bit integer literal",
    "remaining_integer_overflow.bwsl": "Invalid or out-of-range 32-bit integer literal",
    "remaining_unsigned_overflow.bwsl": "Invalid or out-of-range 32-bit integer literal",
    "remaining_hex_overflow.bwsl": "Invalid or out-of-range 32-bit integer literal",
    "remaining_binary_overflow.bwsl": "Invalid or out-of-range 32-bit integer literal",
    "remaining_float_overflow.bwsl": "Invalid or out-of-range float literal",
    "remaining_float32_overflow.bwsl": "Invalid or out-of-range float literal",
    "remaining_enum_fraction.bwsl": "Enum value must be a valid 32-bit integer literal",
    "remaining_enum_overflow.bwsl": "Enum value must be a valid 32-bit integer literal",
    "remaining_array_folded_read.bwsl": "is out of bounds for array of length",
    "remaining_array_folded_store.bwsl": "is out of bounds for array of length",
    "remaining_array_folded_address.bwsl": "is out of bounds for array of length",
    "remaining_array_folded_negative.bwsl": "is out of bounds for array of length",
    "remaining_array_folded_unsigned.bwsl": "is out of bounds for array of length",
    "remaining_array_folded_ternary.bwsl": "is out of bounds for array of length",
    "remaining_duplicate_local.bwsl": "Variable already declared in this scope",
    "remaining_duplicate_array.bwsl": "Variable already declared in this scope",
    "remaining_duplicate_struct.bwsl": "Duplicate struct declaration",
    "remaining_duplicate_case.bwsl": "Duplicate switch case value",
    "remaining_duplicate_default.bwsl": "Duplicate switch default case",
    "uniform_field_assignment.bwsl": "resources.params is read-only",
    "pointer_variable_to_shared.bwsl": "a pointer variable can't point to",
    "enum_payload_shape.bwsl": "cannot implicitly convert float3 to float",
    "store_to_texture.bwsl": "store() writes to a storage image",
    "storage_vector_index_out_of_bounds.bwsl": "index 2 is out of bounds for float2, which has 2 components",
    "vector_index_out_of_bounds.bwsl": "index 3 is out of bounds for mat2, which has 2 columns",
    "struct_init_local_scalar.bwsl": "cannot implicitly convert int to struct Point",
    "struct_init_array_scalar.bwsl": "cannot implicitly convert int to struct Point",
    "struct_assign_matrix.bwsl": "cannot implicitly convert mat2 to struct Point",
    "struct_nested_scalar.bwsl": "cannot implicitly convert int to struct Point",
    "struct_return_scalar.bwsl": "cannot implicitly convert int to struct Point",
    "struct_store_scalar.bwsl": "cannot implicitly convert struct Point to int",
    "struct_to_vector.bwsl": "a built-in type constructor cannot convert a struct",
    "struct_arithmetic.bwsl": "binary operators cannot combine struct values",
    "struct_negation.bwsl": "unary minus requires a numeric value",
    "pointer_comparison.bwsl": "binary operators require values; dereference the pointer",
    "pointer_arithmetic.bwsl": "binary operators require values; dereference the pointer",
    "pointer_to_array_element.bwsl": "cannot store a pointer as a value",
    "pointer_to_struct_field.bwsl": "cannot store a pointer as a value",
    "struct_from_scalar_buffer.bwsl": "cannot implicitly convert int to struct Point",
    "struct_to_scalar_buffer.bwsl": "cannot implicitly convert struct Point to int",
    "struct_store_type_mismatch.bwsl": "cannot assign a value of struct B to struct A",
    "struct_constructor_argument_count.bwsl": "struct A constructor expects 2 argument(s), got 1",
    "struct_constructor_array_length.bwsl": "struct constructor argument must match the field's array length and element type",
    "struct_constructor_array_type.bwsl": "struct constructor argument must match the field's array length and element type",
    "struct_constructor_scalar_for_array.bwsl": "struct constructor argument must match the field's array length and element type",
    "struct_constructor_array_for_scalar.bwsl": "struct constructor argument must match the field's array length and element type",
    "enum_payload_matrix_mismatch.bwsl": "cannot implicitly convert mat3 to mat2; matrix sizes must match",
    "enum_payload_too_large.bwsl": "an enum variant's payload can hold at most 64 scalars",
    "eval_method_recursion.bwsl": "recursion is not supported",
    "vector_to_matrix.bwsl": "cannot implicitly convert float2 to mat2",
    "struct_array_member_type_mismatch.bwsl": "cannot assign a value of struct B to struct A",
    "empty_struct_in_buffer.bwsl": "resources.particles holds struct Empty, which has no fields",
    "struct_assignment_type_mismatch.bwsl": "cannot assign a value of struct B to struct A",
    "storage_struct_field_type_mismatch.bwsl": "cannot assign a value of struct B to struct A",
    "matrix_size_mismatch.bwsl": "cannot implicitly convert mat3 to mat2",
    "enum_payload_struct_mismatch.bwsl": "cannot assign a value of struct B to struct A",
    "pointer_store_to_copy.bwsl": "the pointer points to a temporary copy",
    "pointer_store_to_copy_in_loop.bwsl": "the pointer points to a temporary copy",
    "pointer_store_to_uniform.bwsl": "the pointer points to a resource",
    "inline_depth_exceeded.bwsl": "calls are nested more than 64 deep here",
    "pointer_loop_conditional_reassign.bwsl": "this write through a pointer would be lost",
    "pointer_loop_skip_back_edge.bwsl": "this write through a pointer would be lost",
    "pointer_loop_increment_after_skip.bwsl": "this write through a pointer would be lost",
}

ERROR_CASE_MODULE_DIRS = {
    "reserved_stdlib_module_import_conflict.bwsl": Path("tests/error_cases/stdlib_conflict_modules"),
    "imported_module_diagnostic_file.bwsl": Path("tests/error_cases/diagnostic_module_file_modules"),
}

ERROR_CASE_EXTRA_EXPECTATIONS = {
    # Both stage-IO diagnostics must point at the offending source line.
    "fragment_reads_attribute.bwsl": ["fragment_reads_attribute.bwsl:19:"],
    "varying_type_conflict.bwsl": ["varying_type_conflict.bwsl:15:"],
    # At the second pass's name, not the end of its block.
    "duplicate_pass_name.bwsl": ["duplicate_pass_name.bwsl:14:"],
    # Both the vector and the matrix index are reported.
    "vector_index_out_of_bounds.bwsl": ["index 2 is out of bounds for float2, which has 2 components"],
    # At the call that goes one level too deep.
    "inline_depth_exceeded.bwsl": ["inline_depth_exceeded.bwsl:67:"],
    # At the write the branch or the `skip` makes lost.
    "pointer_loop_conditional_reassign.bwsl": ["pointer_loop_conditional_reassign.bwsl:16:"],
    "pointer_loop_skip_back_edge.bwsl": ["pointer_loop_skip_back_edge.bwsl:12:"],
    "pointer_loop_increment_after_skip.bwsl": ["pointer_loop_increment_after_skip.bwsl:13:"],
    # Each store path reports at its own line.
    "struct_store_type_mismatch.bwsl": [
        "struct_store_type_mismatch.bwsl:9:",
        "struct_store_type_mismatch.bwsl:21:",
        "struct_store_type_mismatch.bwsl:22:",
        "struct_store_type_mismatch.bwsl:23:",
    ],
    "imported_module_diagnostic_file.bwsl": [
        "diagnostic_module_file_modules/Common.bwsl",
        "float4 transformations[9];",
    ],
}

# Follow-on diagnostics that must not appear alongside the expected error.
ERROR_CASE_FORBIDDEN_OUTPUT = {
    # An unresolved call has no type; the enclosing float4(...) must not also
    # report a component-count error for it.
    "texture_param_type_mismatch.bwsl": ["vector constructor expects"],
}

# Exact error counts, for cases where a single source mistake must not be
# reported more than once.
ERROR_CASE_EXPECTED_ERROR_COUNTS = {
    # A dynamic texture array call expands to one call per element; the stage
    # error must be reported once, not once per element.
    "sample_texture_array_in_helper_called_from_compute.bwsl": 1,
    # The rejected call's result keeps its normal type, so returning it from
    # the helper doesn't add an implicit-conversion error.
    "sample_in_helper_called_from_compute.bwsl": 1,
    "derivative_in_helper_called_from_vertex.bwsl": 1,
    # A second @bounds is the only error: its clauses don't join the first
    # one's, so they can't make its range empty or exceed the clause limit.
    "bounds_twice_attribute.bwsl": 1,
    "bounds_twice_field.bwsl": 1,
    "bounds_twice_resource.bwsl": 1,
    "bounds_twice_past_clause_limit.bwsl": 1,
}

def diagnostic_output_contains(output: str, expected: str) -> bool:
    if expected in output:
        return True
    if "/" in expected or "\\" in expected:
        return expected.replace("\\", "/") in output.replace("\\", "/")
    return False

# Position checks against `bwslc -ast-json` output, keyed by fixture stem in
# tests/ast_json/. Each entry's "match" keys must select exactly one node in
# the AST (matched against the node's own JSON fields, so "line" can be used
# to disambiguate repeated names); "expect" keys are then compared verbatim.
# Guards the node-position fixes: VARIABLE_DECL, IDENTIFIER, FUNCTION_CALL,
# and UNARY_OP used to report the position of the token *before* the
# construct, and VARIABLE_DECL lacked typeLine/typeColumn/nameLine/nameColumn.
AST_JSON_POSITION_TESTS = {
    "positions": [
        # float2 normalized = pos - center;
        {
            "match": {"type": "VARIABLE_DECL", "name": "normalized"},
            "expect": {"line": 10, "column": 9, "typeLine": 10, "typeColumn": 9,
                       "nameLine": 10, "nameColumn": 16},
        },
        {
            "match": {"type": "IDENTIFIER", "name": "pos"},
            "expect": {"line": 10, "column": 29},
        },
        # float2 basis = float2(cos(angle), sin(angle));
        {
            "match": {"type": "VARIABLE_DECL", "name": "basis"},
            "expect": {"line": 11, "column": 9, "typeLine": 11, "typeColumn": 9,
                       "nameLine": 11, "nameColumn": 16},
        },
        {
            "match": {"type": "FUNCTION_CALL", "name": "float2", "line": 11},
            "expect": {"column": 24},
        },
        {
            "match": {"type": "FUNCTION_CALL", "name": "cos"},
            "expect": {"line": 11, "column": 31},
        },
        {
            "match": {"type": "FUNCTION_CALL", "name": "sin"},
            "expect": {"line": 11, "column": 43},
        },
        # float s = -basis.y;
        {
            "match": {"type": "VARIABLE_DECL", "name": "s"},
            "expect": {"line": 12, "column": 9, "typeLine": 12, "typeColumn": 9,
                       "nameLine": 12, "nameColumn": 15},
        },
        {
            "match": {"type": "UNARY_OP", "op": "NEGATE"},
            "expect": {"line": 12, "column": 19},
        },
        {
            "match": {"type": "IDENTIFIER", "name": "basis", "line": 12},
            "expect": {"column": 20},
        },
        {
            "match": {"type": "FUNCTION", "name": "rotate"},
            "expect": {"line": 9, "column": 5},
        },
        # float2 rotated = rotate(attributes.position.xy, float2(0.5, 0.5), 1.0);
        {
            "match": {"type": "VARIABLE_DECL", "name": "rotated"},
            "expect": {"line": 21, "column": 13, "typeLine": 21, "typeColumn": 13,
                       "nameLine": 21, "nameColumn": 20},
        },
        {
            "match": {"type": "FUNCTION_CALL", "name": "rotate"},
            "expect": {"line": 21, "column": 30},
        },
        {
            "match": {"type": "IDENTIFIER", "name": "attributes"},
            "expect": {"line": 21, "column": 37},
        },
        # Nested call in an argument list.
        {
            "match": {"type": "FUNCTION_CALL", "name": "float2", "line": 21},
            "expect": {"column": 61},
        },
        # output.position = float4(rotated, 0.0, 1.0);
        {
            "match": {"type": "IDENTIFIER", "name": "rotated"},
            "expect": {"line": 22, "column": 38},
        },
    ],
}

# Semantic references emitted only by `-ast-json`. The expected IDs exercise
# both real SoA nodes (`TYPE:index`) and owner-scoped declarations that do not
# have AST nodes of their own (parameters, fields, and stage interfaces).
AST_JSON_REFERENCE_TESTS = {
    "references": {
        "symbols": [
            {
                "match": {"kind": "module", "name": "ReferenceMath"},
                "expect": {"id": "MODULE:0", "declaration": "MODULE:0",
                           "stableId": "module:ReferenceMath"},
            },
            {
                "match": {"kind": "struct", "name": "Payload"},
                "expect": {"id": "STRUCT_DECL:0", "owner": "MODULE:0",
                           "stableId": "module:ReferenceMath/type:Payload"},
            },
            {
                "match": {"kind": "struct-field", "name": "uv"},
                "expect": {"id": "STRUCT_DECL:0/field:0", "owner": "STRUCT_DECL:0",
                           "type": "float2", "definitions": ["ASSIGNMENT:0"],
                           "stableId": "module:ReferenceMath/type:Payload/field:uv"},
            },
            {
                "match": {"kind": "function", "name": "makePayload"},
                "expect": {"id": "FUNCTION:0", "owner": "MODULE:0", "type": "Payload",
                           "stableId": "module:ReferenceMath/function:makePayload(float2)->Payload"},
            },
            {
                "match": {"kind": "parameter", "name": "sourceUv"},
                "expect": {"id": "FUNCTION:0/parameter:0", "owner": "FUNCTION:0",
                           "type": "float2",
                           "stableId": "module:ReferenceMath/function:makePayload(float2)->Payload/parameter:0"},
            },
            {
                "match": {"kind": "attribute", "name": "position"},
                "expect": {"id": "ATTRIBUTE_DECL:0", "owner": "PIPELINE:0",
                           "type": "float3",
                           "stableId": "pipeline:AstJsonReferences/attribute:position"},
            },
            {
                "match": {"kind": "stage-interface", "name": "uv"},
                "expect": {"id": "PASS:0/interface:uv", "owner": "PASS:0",
                           "type": "float2", "definitions": ["ASSIGNMENT:4"],
                           "stableId": "pipeline:AstJsonReferences/pass:Main/interface:uv"},
            },
            {
                "match": {"kind": "core-type", "name": "float2"},
                "expect": {"id": "builtin:type:float2", "owner": "builtin",
                           "stableId": "builtin:type:float2"},
            },
        ],
        "references": [
            {"to": "MODULE:0", "role": "import", "from_prefix": "PIPELINE:0/import:"},
            {"to": "FUNCTION:0", "role": "call", "from_prefix": "FUNCTION_CALL:"},
            {"to": "FUNCTION:0/parameter:0", "role": "read", "from_prefix": "IDENTIFIER:"},
            {"to": "STRUCT_DECL:0/field:0", "role": "write", "from_prefix": "MEMBER_ACCESS:"},
            {"to": "STRUCT_DECL:0/field:0", "role": "member", "from_prefix": "MEMBER_ACCESS:"},
            {"to": "ATTRIBUTE_DECL:0", "role": "attribute", "from_prefix": "MEMBER_ACCESS:"},
            {"to": "PASS:0/interface:uv", "role": "output", "from_prefix": "MEMBER_ACCESS:"},
            {"to": "PASS:0/interface:uv", "role": "input", "from_prefix": "MEMBER_ACCESS:"},
            {"to": "builtin:type:float2", "role": "type", "from_prefix": "VARIABLE_DECL:"},
        ],
    },
    "builtin_result_types": {
        "symbols": [
            {
                "match": {"kind": "struct", "name": "BwslModfResult"},
                "expect": {"id": "builtin:type:BwslModfResult", "owner": "builtin"},
            },
            {
                "match": {"kind": "struct-field", "name": "mantissa"},
                "expect": {"id": "builtin:type:BwslFrexpResult/field:mantissa",
                           "owner": "builtin:type:BwslFrexpResult", "type": "float"},
            },
        ],
        "references": [
            {"to": "FUNCTION:0", "role": "call", "from_prefix": "FUNCTION_CALL:"},
            {"to": "builtin:type:BwslModfResult", "role": "construct", "from_prefix": "FUNCTION_CALL:"},
            {"to": "builtin:type:BwslModfResult", "role": "type", "from_prefix": "FUNCTION:0/parameter:"},
            {"to": "builtin:type:BwslModfResult/field:whole", "role": "member", "from_prefix": "MEMBER_ACCESS:"},
            {"to": "builtin:type:BwslFrexpResult/field:mantissa", "role": "member", "from_prefix": "MEMBER_ACCESS:"},
        ],
    },
}

FORBIDDEN_SOURCE_ALIAS_NAMES = (
    "mix",
    "frac",
    "inversesqrt",
    "dFdx",
    "dFdy",
    "dFdxFine",
    "dFdyFine",
    "dFdxCoarse",
    "dFdyCoarse",
    "fwidthFine",
    "fwidthCoarse",
)

TOP_LEVEL_EXPECTED_ERROR_TESTS = {
    "resources_undeclared_error": "Resource not declared in pipeline resources block",
}

TEXT_GOLDEN_SUFFIXES = {".metal", ".hlsl", ".glsl", ".gles", ".vert", ".frag", ".comp"}

EQUIV_BACKENDS = ("spirv", "hlsl", "glsl")
STAGE_SUFFIXES = ("vert", "frag", "comp")
KNOWN_TEST_STEMS: set[str] = set()

# Extra backends for translation expectations: "gles_*" keys then check the
# direct GLES backend, and "wgsl_*" keys the native WGSL backend.
TRANSLATION_EXTRA_ARGS = {
    "interpolation_centroid": ("-gles-direct", "-wgsl"),
    "wgsl_derivative_uniformity": ("-wgsl",),
    "wgsl_derivative_uniform_flow": ("-wgsl",),
    "wgsl_reserved_field_names": ("-wgsl",),
    "wgsl_array_fills": ("-wgsl",),
    "phi_variables": ("--optimizations", "phi-variables"),
    "phi_variables_output_store": ("--optimizations", "phi-variables"),
    "branch_hints_unenforced": ("--optimizations", "no-enforce-branch-hints"),
    "loop_unrolling": ("--optimizations", "loop-unrolling"),
}

TRANSLATION_EXPECTATION_TESTS = {
    # Known indices: only the index read at run time stays dynamic.
    "constant_vector_index": {
        "frag": {
            "spirv_count_exactly": {"OpVectorExtractDynamic": 1},
            "spirv_not_contains": ["OpVectorInsertDynamic", "OpSelect"],
        },
    },
    "struct_in_place_mutation": {
        "frag": {
            "ir_contains": ["LOCAL_INDEX_PTR", "LOCAL_STORE"],
            "ir_not_contains": ["STRUCT_ARRAY_INSERT", "STRUCT_ARRAY_EXTRACT"],
            "spirv_not_contains": ["OpPhi %State", "OpPhi %Item"],
        },
    },
    "uniform_struct_dynamic_index": {
        "frag": {
            "spirv_contains": ["OpAccessChain %_ptr_Uniform_v4float", "OpAccessChain %_ptr_Uniform_mat4v4float"],
            "spirv_not_contains": ["OpAccessChain %_ptr_Function"],
        },
    },
    "interpolation_decorators": {
        "vert": {
            "spirv_contains": [
                "OpDecorate %v_materialIndex Flat",
                "OpDecorate %v_screenUV NoPerspective",
            ],
            "hlsl_contains": [
                "nointerpolation float v_materialIndex : TEXCOORD0",
                "noperspective float2 v_screenUV : TEXCOORD1",
            ],
            "glsl_contains": [
                "layout(location = 0) flat out float v_materialIndex",
                "layout(location = 1) noperspective out vec2 v_screenUV",
            ],
            "gles_contains": [
                "#extension GL_NV_shader_noperspective_interpolation : require",
                "flat out float v_materialIndex",
                "noperspective out vec2 v_screenUV",
            ],
        },
        "frag": {
            "spirv_contains": [
                "OpDecorate %v_materialIndex Flat",
                "OpDecorate %v_screenUV NoPerspective",
            ],
            "metal_contains": [
                "float v_materialIndex [[user(locn0), flat]]",
                "float2 v_screenUV [[user(locn1), center_no_perspective]]",
            ],
            "hlsl_contains": [
                "nointerpolation float v_materialIndex : TEXCOORD0",
                "noperspective float2 v_screenUV : TEXCOORD1",
            ],
            "glsl_contains": [
                "layout(location = 0) flat in float v_materialIndex",
                "layout(location = 1) noperspective in vec2 v_screenUV",
            ],
            "gles_contains": [
                "#extension GL_NV_shader_noperspective_interpolation : require",
                "precision highp float;",
                "flat in float v_materialIndex",
                "noperspective in vec2 v_screenUV",
            ],
            "gles_not_contains": ["mediump"],
        },
    },
    "interpolation_centroid": {
        "vert": {
            "spirv_contains": [
                "OpDecorate %v_atlasUV Centroid",
                "OpDecorate %v_screenUV Centroid",
                "OpDecorate %v_screenUV NoPerspective",
            ],
            "spirv_not_contains": ["OpDecorate %v_plainUV Centroid"],
            "hlsl_contains": [
                "centroid float2 v_atlasUV : TEXCOORD0",
                "noperspective centroid float2 v_screenUV : TEXCOORD1",
                "noperspective centroid float v_shade : TEXCOORD2",
            ],
            "glsl_contains": [
                "layout(location = 0) centroid out vec2 v_atlasUV",
                "layout(location = 1) noperspective centroid out vec2 v_screenUV",
                "layout(location = 3) out vec2 v_plainUV",
            ],
            "gles_contains": [
                "#extension GL_NV_shader_noperspective_interpolation : require",
                "\ncentroid out vec2 v_atlasUV;",
                "noperspective centroid out vec2 v_screenUV;",
                "noperspective centroid out float v_shade;",
                "\nout vec2 v_plainUV;",
            ],
            "wgsl_contains": [
                "@location(0) @interpolate(perspective, centroid)",
                "@location(1) @interpolate(linear, centroid)",
                "@location(2) @interpolate(linear, centroid)",
            ],
            "wgsl_not_contains": ["@location(3) @interpolate"],
        },
        "frag": {
            "spirv_contains": [
                "OpDecorate %v_atlasUV Centroid",
                "OpDecorate %v_screenUV Centroid",
                "OpDecorate %v_screenUV NoPerspective",
            ],
            "spirv_not_contains": ["OpDecorate %v_plainUV Centroid"],
            "metal_contains": [
                "float2 v_atlasUV [[user(locn0), centroid_perspective]]",
                "float2 v_screenUV [[user(locn1), centroid_no_perspective]]",
                "float v_shade [[user(locn2), centroid_no_perspective]]",
                "float2 v_plainUV [[user(locn3)]]",
            ],
            "hlsl_contains": [
                "centroid float2 v_atlasUV : TEXCOORD0",
                "noperspective centroid float2 v_screenUV : TEXCOORD1",
            ],
            "glsl_contains": [
                "layout(location = 0) centroid in vec2 v_atlasUV",
                "layout(location = 1) noperspective centroid in vec2 v_screenUV",
            ],
            "gles_contains": [
                "#extension GL_NV_shader_noperspective_interpolation : require",
                "\ncentroid in vec2 v_atlasUV;",
                "noperspective centroid in vec2 v_screenUV;",
                "noperspective centroid in float v_shade;",
                "\nin vec2 v_plainUV;",
            ],
            "wgsl_contains": [
                "@location(0) @interpolate(perspective, centroid)",
                "@location(1) @interpolate(linear, centroid)",
                "@location(2) @interpolate(linear, centroid)",
            ],
            "wgsl_not_contains": ["@location(3) @interpolate"],
        },
    },
    # Implicit derivatives in control flow WGSL can't prove uniform (the
    # BWSL semantics of every other target) turn the uniformity analysis off;
    # straight-line code keeps it.
    "wgsl_derivative_uniformity": {
        "frag": {
            "wgsl_contains": ["diagnostic(off, derivative_uniformity);", "textureSample(", "fwidth("],
        },
    },
    "wgsl_derivative_uniform_flow": {
        "frag": {
            "wgsl_contains": ["textureSample(", "fwidth("],
            "wgsl_not_contains": ["diagnostic("],
        },
    },
    # Members are named by field index; f16 is a reserved word in WGSL.
    "wgsl_reserved_field_names": {
        "frag": {
            "wgsl_contains": ["f16_: f32,", ".f16_", "f17: f32,", "f32_: f32,", ".f32_", "f64_: f32,", ".f64_"],
            "wgsl_not_contains": ["f16:", ".f16;", ".f16 ", ".f16,", "f32:", "f64:"],
        },
    },
    # Issue #260: constant tables are initialized where declared; arrays also
    # written later, or with runtime values, are assigned at once in place.
    "wgsl_array_fills": {
        "frag": {
            "wgsl_contains": [
                "var v0: array<f32, 4> = array<f32, 4>((54.0f), (53.0f), (56.0f), (60.0f));",
                "= array<vec2<f32>, 3>(vec2<f32>((1.0f), (2.0f)), vec2<f32>((3.0f), (4.0f)), vec2<f32>((5.0f), (6.0f)));",
                "= array<i32, 3>((7i), (8i), (9i));",
                "            v3 = array<f32, 3>((10.0f), (11.0f), (12.0f));",
                "    v4 = array<f32, 2>(bwsl_varying_0.y, (13.0f));",
                "[(0i)] = (14.0f);",
                "[(2i)] = (15.0f);",
            ],
            "wgsl_not_contains": ["[0u] = ", "[1u] = "],
        },
    },
    # Issue #204: texture_size has one component per native dimension.
    "texture_size_dimensions": {
        "frag": {
            "spirv_count_exactly": {"OpImageQuerySizeLod %v2int": 2, "OpImageQuerySizeLod %v3int": 4},
            "metal_contains": ["get_depth(1)", "t_layers.get_array_size()", "t_shadowLayers.get_array_size()"],
            "hlsl_contains": ["GetDimensions(Level, ret.x, ret.y, ret.z, Param)"],
            "glsl_contains": ["textureSize(t_volume, 0).z"],
        },
    },
    "texture_size_texture_array": {
        "frag": {
            "spirv_count_exactly": {"OpImageQuerySizeLod %v3int": 6},
            "spirv_not_contains": ["OpImageQuerySizeLod %v2int"],
        },
    },
    "eval_vector_arithmetic": {
        "comp": {
            "glsl_contains": [
                "_m0[0] = vec4(0.5, 0.5, 0.625, 0.5);",
                "_m0[1] = vec4(1.5, 2.5, 0.625, 8.0);",
                "_m0[2] = vec4(2.5, 4.5, 6.5, 0.0);",
                "_m0[3] = vec4(1.0, 1.5, 0.0, 1.0);",
                "_m0[4] = vec4(0.5, -0.5, -1.5, 0.5);",
                "_m0[0] = ivec4(-3, 3, -4, 7);",
                "_m0[1] = ivec4(-1, 1, -2, -24);",
                "_m0[0] = uvec4(7u, 11u, 2u, 3u);",
            ],
        },
    },
    "pipeline_const_eval_call": {
        "comp": {
            "glsl_contains": [
                "_m0[0] = 4.5;",
                "_m0[1] = 9.0;",
                "7.5 + ",
                "_m0[5] = 18.0;",
                "_m0[6] = 9.25;",
                "_m0[7] = 40.5;",
                "_m0[8] = 30.0;",
            ],
        },
    },
    "output_depth_builtin": {
        "frag": {
            "spirv_contains": [
                "BuiltIn FragDepth",
                "OpStore %gl_FragDepth",
            ],
            "metal_contains": ["[[depth(any)]]"],
            "hlsl_contains": ["SV_Depth"],
            "glsl_contains": ["gl_FragDepth"],
            "gles_contains": ["gl_FragDepth"],
        },
    },
    "ssa_complex": {
        "vert": {
            "ir_contains": ["PHI", "BRANCH"],
            "spirv_contains": ["OpPhi"],
            "hlsl_count_at_least": {"for (": 4, "if (": 8, "break;": 2},
            "glsl_count_at_least": {"for (": 4, "if (": 8, "break;": 2},
        },
    },
    # Issue #160: only the loop-carried `sum` and `i` (twice) and the
    # inlined functions' own merges get phis, not their locals or return flag.
    # With phi-variables, SPIRV-Cross's input (-all) keeps
    # `sum`'s two phis in one Function variable: 4 OpPhi remain.
    # The output store reads a's previous value: a's phis stay phis.
    "phi_variables_output_store": {
        "frag": {
            "spirv_contains": ["OpPhi %v4float"],
        },
    },
    "phi_variables": {
        "frag": {
            "spirv_count_exactly": {"OpPhi": 4},
            "glsl_contains": ["for (int"],
        },
    },
    # Only the loop with a break and the one with a run-time bound stay.
    "loop_unrolling": {
        "frag": {
            "spirv_count_exactly": {"OpLoopMerge": 2},
        },
    },
    "ssa_dead_loop_phis": {
        "frag": {
            "ir_count_exactly": {"  PHI r": 6},
            "spirv_count_exactly": {"OpPhi": 6},
        },
    },
    # @branch: DontFlatten, the && in its body branches, and best/found live
    # in one-element arrays. @flatten: Flatten. GLES gets no hint at all.
    "branch_hints": {
        "frag": {
            "spirv_contains": ["OpTypeArray %float %uint_1", "OpTypeArray %bool %uint_1"],
            # "Flatten" also counts the DontFlatten.
            "spirv_count_exactly": {"DontFlatten": 1, "Flatten": 2, "OpLogicalAnd": 0},
            "hlsl_contains": ["[branch]", "[flatten]"],
            "glsl_contains": ["SPIRV_CROSS_BRANCH", "SPIRV_CROSS_FLATTEN", "[1];"],
            "gles_contains": ["[1];"],
        },
    },
    "branch_hints_unenforced": {
        "frag": {
            "spirv_count_exactly": {"DontFlatten": 1, "OpTypeArray %float %uint_1": 0,
                                    "OpLogicalAnd": 1},
            "hlsl_contains": ["[branch]"],
        },
    },
    # Issue #189: first_bit_high is FindSMsb on int and FindUMsb on uint.
    "intrinsics_bit_indices": {
        "frag": {
            "spirv_contains": ["OpBitCount", "FindSMsb", "FindUMsb", "FindILsb"],
            "glsl_contains": ["bitCount(", "findMSB(", "findLSB("],
            "hlsl_contains": ["countbits(", "firstbithigh(", "firstbitlow("],
            "metal_contains": ["popcount(", "spvFindSMSB(", "spvFindUMSB(", "spvFindLSB("],
        },
    },
    # Unsigned fields, including uint vector components, zero-extend.
    "intrinsics_bitfield": {
        "frag": {
            "spirv_contains": ["OpBitReverse", "OpBitFieldSExtract", "OpBitFieldUExtract", "OpBitFieldInsert"],
            "spirv_count_exactly": {"OpBitFieldUExtract": 2, "OpBitFieldSExtract": 2},
        },
    },
    "types_matrices": {
        "vert": {
            "ir_contains": ["MAT_CONSTRUCT", "COS", "SIN"],
            "spirv_contains": ["OpMatrixTimesVector", "OpMatrixTimesMatrix"],
            "metal_contains": ["float4x4"],
            "hlsl_contains": ["float4x4", "mul("],
            "glsl_contains": ["mat4("],
            "gles_contains": ["mat4("],
        },
    },
    "bug_mat3_multiply": {
        "frag": {
            "ir_contains": ["MAT_CONSTRUCT", "CROSS"],
            "spirv_contains": ["OpCompositeConstruct %mat3v3float", "OpMatrixTimesVector"],
            "metal_contains": ["float3x3(", "cross("],
            "hlsl_contains": ["float3x3(", "cross(", "mul("],
            "glsl_contains": ["mat3(", "cross("],
            "gles_contains": ["mat3(", "cross("],
        },
    },
    "backend_vector_math": {
        "vert": {
            "ir_contains": ["CROSS", "MAT_CONSTRUCT", "PHI"],
            "spirv_contains": ["OpPhi", "OpMatrixTimesVector"],
            "metal_contains": ["float3x3(", "cross("],
            "hlsl_contains": ["float3x3(", "cross("],
            "glsl_contains": ["mat3(", "cross("],
            "gles_contains": ["mat3(", "cross("],
        },
        "frag": {
            "ir_contains": ["FACEFORWARD", "REFLECT", "REFRACT", "MAT_CONSTRUCT"],
            "spirv_contains": ["Reflect", "Refract", "FaceForward", "OpMatrixTimesVector"],
            "metal_contains": ["faceforward(", "reflect(", "refract(", "float3x3("],
            "hlsl_contains": ["faceforward(", "reflect(", "refract(", "float3x3("],
            "glsl_contains": ["faceforward(", "reflect(", "refract(", "mat3("],
            "gles_contains": ["faceforward(", "reflect(", "refract(", "mat3("],
        },
    },
    "intrinsics_math_live": {
        "vert": {
            "ir_contains": ["FABS", "FRACT", "FCLAMP", "SMOOTHSTEP", "LERP", "MOD", "SIGN", "NORMALIZE"],
        },
        "frag": {
            "hlsl_contains": ["smoothstep(", "mod(", "normalize("],
            "glsl_contains": ["smoothstep(", "fract(", "mod(", "normalize("],
            "metal_contains": ["smoothstep(", "mod(", "fast::normalize("],
        },
    },
    "intrinsics_exp_trig_live": {
        "vert": {
            "ir_contains": ["RADIANS", "SIN", "COS", "TAN", "ATAN2", "EXP2", "SQRT", "RSQRT"],
        },
        "frag": {
            "hlsl_contains": ["sin(", "cos(", "tan(", "degrees(", "log2(", "pow("],
            "glsl_contains": ["sin(", "cos(", "tan(", "degrees(", "log2(", "pow("],
            "metal_contains": ["sin(", "cos(", "tan(", "degrees(", "log2("],
        },
    },
    "module_math_live": {
        "vert": {
            "ir_contains": ["RSQRT"],
            "hlsl_contains": ["rsqrt("],
        },
        "frag": {
            "ir_contains": ["RSQRT", "NORMALIZE", "SATURATE"],
            "hlsl_contains": ["rsqrt(", "normalize("],
        },
    },
    "module_color_live": {
        "frag": {
            "ir_contains": ["POW"],
            "hlsl_contains": ["pow(", "clamp("],
            "glsl_contains": ["pow(", "clamp("],
            "metal_contains": ["pow", "clamp("],
        },
    },
    "module_line2d_live": {
        "frag": {
            "ir_contains": ["LENGTH", "SQRT", "DOT"],
            "hlsl_contains": ["length(", "sqrt(", "dot("],
            "glsl_contains": ["length(", "sqrt(", "dot("],
            "metal_contains": ["length(", "sqrt(", "dot("],
        },
    },
    # The vertex stage's seeds are constants, so its hashes fold away; the
    # fragment stage seeds one call from the pixel position.
    "module_random_live": {
        "vert": {
            "ir_contains": ["SIN", "COS"],
            "hlsl_contains": ["sin(", "cos("],
        },
        "frag": {
            "ir_contains": ["XOR", "SHR", "IMUL", "NORMALIZE", "SIN", "COS"],
            "hlsl_contains": ["normalize("],
        },
    },
    # #208: `.length` on a multi-dimensional array is the outer dimension and
    # on a partly indexed one the next dimension, not the flattened count.
    "arrays_multidim_length": {
        "comp": {
            "glsl_contains": [
                "_m0[0] = 2000;",
                "_m0[1] = 3000;",
                "_m0[2] = 3000;",
                "_m0[3] = 2000;",
                "_m0[4] = 3000;",
                "_m0[5] = 4000;",
                "_m0[6] = 3000 + ",
                "< 2;",
                "< 3;",
            ],
            "glsl_not_contains": ["6000", "24000", "< 6;"],
        },
    },
    # Shapes are scoped: once the inner `float[4][5] g` ends, `g[1][2]` uses
    # the outer stride 3, not 5.
    "arrays_multidim_shadowing": {
        "comp": {
            "glsl_contains": ["[5u] =", "[19u] =", "[5u] +", "[19u];"],
            "glsl_not_contains": ["[7u]"],
        },
    },
    "modules_pbr_lighting": {
        "frag": {
            "ir_contains": ["NORMALIZE", "LERP", "POW"],
            "hlsl_contains": ["lerp(", "normalize(", "pow("],
            "glsl_contains": ["mix(", "normalize(", "pow("],
            "metal_contains": ["normalize(", "pow", "max("],
        },
    },
}


def run_command(args: list[str], cwd: Path | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        args,
        cwd=cwd,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        encoding="utf-8",
        errors="replace",
    )


@dataclass
class CompilerFileResult:
    returncode: int
    stdout: str
    doc: dict | None = None


def path_key(path: Path | str) -> Path:
    return Path(path).resolve()


def diagnostics_to_text(doc: dict) -> str:
    lines: list[str] = []
    for diagnostic in doc.get("diagnostics", []):
        file_name = diagnostic.get("file", "")
        line = diagnostic.get("line")
        column = diagnostic.get("column")
        message = diagnostic.get("message", "")
        if file_name and line and column:
            lines.append(f"{file_name}:{line}:{column}: {message}")
        elif file_name and line:
            lines.append(f"{file_name}:{line}: {message}")
        elif file_name:
            lines.append(f"{file_name}: {message}")
        elif message:
            lines.append(message)

        for context in diagnostic.get("context", []):
            text = context.get("text")
            if text:
                lines.append(text)

    return "\n".join(lines)


def result_from_doc(doc: dict) -> CompilerFileResult:
    return CompilerFileResult(
        returncode=0 if doc.get("success") is True else 1,
        stdout=diagnostics_to_text(doc),
        doc=doc,
    )


def failed_result(message: str, returncode: int = 1) -> CompilerFileResult:
    return CompilerFileResult(returncode=returncode, stdout=message)


def run_compiler_batch(
    bwslc: Path,
    root: Path,
    files: list[Path],
    output_dir: Path,
    modules_dir: Path,
    compile_args: list[str] | tuple[str, ...] = (),
    timeout: float | None = None,
) -> dict[Path, CompilerFileResult]:
    if not files:
        return {}

    options = [
        "-o",
        str(output_dir),
        "-modules",
        str(modules_dir),
        *compile_args,
        "-errors-json",
    ]

    try:
        # A growing error suite can exceed the Windows command-line limit.
        # Use the same manifest path on every host and keep one invocation
        # per group so files still share the compiler's module cache.
        with tempfile.TemporaryDirectory(prefix="bwsl_batch_") as tmp:
            manifest = Path(tmp) / "inputs.txt"
            manifest.write_text("".join(f"{root / path}\n" for path in files), encoding="utf-8")
            result = subprocess.run(
                [str(bwslc), "-manifest", str(manifest), *options],
                cwd=root,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=timeout,
            )
    except subprocess.TimeoutExpired as exc:
        stdout = exc.stdout if isinstance(exc.stdout, str) else ""
        stderr = exc.stderr if isinstance(exc.stderr, str) else ""
        message = stdout.strip()
        if stderr.strip():
            if message:
                message += "\n"
            message += stderr.strip()
        if message:
            message += "\n"
        message += f"bwslc timed out after {timeout:g} seconds"
        return {path_key(path): failed_result(message, returncode=-1) for path in files}

    if result.returncode not in (0, 1):
        unsigned_code = result.returncode & 0xFFFFFFFF
        message = result.stdout.strip()
        if result.stderr.strip():
            if message:
                message += "\n"
            message += result.stderr.strip()
        if message:
            message += "\n"
        message += f"process exited with code {result.returncode} (0x{unsigned_code:08X})"
        return {path_key(path): failed_result(message, result.returncode) for path in files}

    try:
        doc = json.loads(result.stdout)
    except json.JSONDecodeError as exc:
        stderr = f" stderr={result.stderr[:400]!r}" if result.stderr else ""
        message = f"invalid batch diagnostics JSON: {exc}: {result.stdout[:800]!r}{stderr}"
        return {path_key(path): failed_result(message, result.returncode) for path in files}

    requested = {path_key(path): path for path in files}
    outcomes: dict[Path, CompilerFileResult] = {}

    if doc.get("batch") is True:
        file_docs = doc.get("files", [])
        if not isinstance(file_docs, list):
            message = f"batch diagnostics JSON has no files array: {doc!r}"[:800]
            return {path_key(path): failed_result(message, result.returncode) for path in files}

        for file_doc in file_docs:
            if not isinstance(file_doc, dict):
                continue
            file_name = file_doc.get("file")
            if not file_name:
                continue
            key = path_key(file_name)
            if key in requested:
                outcomes[key] = result_from_doc(file_doc)
    elif len(files) == 1:
        outcomes[path_key(files[0])] = result_from_doc(doc)
    else:
        message = f"expected batch diagnostics JSON for {len(files)} files, got: {doc!r}"[:800]
        return {path_key(path): failed_result(message, result.returncode) for path in files}

    missing = [path for key, path in requested.items() if key not in outcomes]
    for path in missing:
        outcomes[path_key(path)] = failed_result(
            f"batch diagnostics JSON omitted {path}: {result.stdout[:800]!r}",
            result.returncode,
        )

    return outcomes


def build_compiler(root: Path) -> bool:
    if os.name == "nt":
        result = run_command(["cmd", "/c", "build.bat", "bwslc"], cwd=root)
    else:
        result = run_command(["make", "build"], cwd=root)
    if result.returncode != 0:
        sys.stdout.write(result.stdout)
        return False
    return True


def compiler_path(root: Path) -> Path:
    exe_path = root / "build" / "bwslc.exe"
    if exe_path.exists():
        return exe_path
    return root / "build" / "bwslc"


def has_metal_tooling() -> bool:
    return sys.platform == "darwin" and shutil.which("xcrun") is not None


def has_hlsl_tooling() -> bool:
    return shutil.which(DXC) is not None


def has_glsl_tooling() -> bool:
    return shutil.which("glslangValidator") is not None


def find_tool(name: str) -> Path | None:
    path = shutil.which(name)
    if path is not None:
        return Path(path)

    candidates: list[Path] = []
    vulkan_sdk = os.environ.get("VULKAN_SDK")
    if vulkan_sdk:
        candidates.append(Path(vulkan_sdk) / "bin")

    sdk_root = Path.home() / "VulkanSDK"
    if sdk_root.exists():
        candidates.extend(sdk_root.glob("*/*/bin"))
        candidates.extend(sdk_root.glob("*/bin"))

    candidates.extend(Path(p) for p in ("/usr/local/bin", "/opt/homebrew/bin"))

    names = [name]
    if os.name == "nt" and not name.lower().endswith(".exe"):
        names.insert(0, f"{name}.exe")

    for directory in candidates:
        for exe_name in names:
            candidate = directory / exe_name
            if candidate.is_file():
                return candidate
    return None


def has_spirv_val_tooling() -> bool:
    return find_tool("spirv-val") is not None


def has_spirv_dis_tooling() -> bool:
    return find_tool("spirv-dis") is not None


def validate_spirv(spv_path: Path,
                   target_env: str = "vulkan1.2") -> tuple[bool, str]:
    """Run spirv-val on a SPIR-V binary. Returns (ok, stderr-on-failure).

    Catches malformed modules that would otherwise reach the driver: bad
    binding decorations, missing types, invalid control flow, etc. Cheap
    enough (~1ms/shader) to run on every backend output in the suite.
    """
    spirv_val = find_tool("spirv-val")
    if spirv_val is None:
        return False, "spirv-val was not found in PATH, VULKAN_SDK, or common install locations"

    result = run_command([
        str(spirv_val), "--target-env", target_env, str(spv_path),
    ])
    if result.returncode != 0:
        return False, result.stdout.strip()
    return True, ""


HLSL_PROFILE = {"vert": "vs_6_0", "frag": "ps_6_0", "comp": "cs_6_0"}
GLSLANG_STAGE = {"vert": "vert", "frag": "frag", "comp": "comp"}


def stage_from_filename(path: Path) -> str | None:
    for suffix in reversed(path.suffixes):
        stage = suffix.lstrip(".")
        if stage in STAGE_SUFFIXES:
            return stage

    parts = path.stem.rsplit("_", 1)
    if len(parts) != 2:
        return None
    stage = parts[1]
    return stage if stage in STAGE_SUFFIXES else None


def is_module_file(path: Path) -> bool:
    pattern = re.compile(r"^(module|pipeline)\b")
    saw_module = False
    for line in path.read_text(encoding="utf-8").splitlines():
        match = pattern.match(line)
        if not match:
            continue
        if match.group(1) == "pipeline":
            return False
        saw_module = True
    return saw_module


def check_inline_return_jump(path: Path) -> tuple[bool, str]:
    with path.open("r", encoding="utf-8") as f:
        data = json.load(f)

    ir = data.get("ir", "")
    branch_count = sum(1 for line in ir.splitlines() if " BRANCH " in line)
    # A return must not jump out of the inlined body. The only jumps allowed
    # are those over an else, which an early return folded into an if/else
    # (issue #156) produces: the instruction after one is a branch's false
    # target.
    else_starts = {int(m.group(1)) for m in re.finditer(r"\bBRANCH\s+\S+\s+\? -> \d+ : (\d+)", ir)}
    for m in re.finditer(r"\[\s*(\d+)\]\s+JUMP\b", ir):
        if int(m.group(1)) + 1 not in else_starts:
            return False, "Unexpected inline return jump in IR"
    if branch_count < 1:
        return False, f"Expected a branch around the early return, found {branch_count}"
    return True, ""


def check_inline_return_loop(path: Path) -> tuple[bool, str]:
    with path.open("r", encoding="utf-8") as f:
        data = json.load(f)

    ir = data.get("ir", "")
    spirv = data.get("spirv_dis", "")
    has_spirv_disassembly = any(
        marker in spirv for marker in ("OpCapability", "OpMemoryModel", "OpEntryPoint", "OpFunction")
    )

    if has_spirv_disassembly:
        if "OpLogicalAnd" in spirv:
            return True, ""
        # A loop whose own condition is always true (`loop { } until`)
        # branches on the negated return flag alone, right after its merge.
        negated = set(re.findall(r"(%\w+) = OpLogicalNot", spirv))
        header = re.search(r"OpLoopMerge[^\n]*\n\s*OpBranchConditional (%\w+)", spirv)
        if header and header.group(1) in negated:
            return True, ""
        return False, "Missing return guard in the loop condition in SPIR-V"

    and_match = re.search(r"\bAND\s+(r\d+)\s+<-", ir)
    branch_match = re.search(r"\bBRANCH\s+(r\d+)\s+\? ->", ir)
    if and_match and branch_match and and_match.group(1) == branch_match.group(1):
        return True, ""

    return False, "Missing return guard AND->BRANCH pattern in IR fallback"


def collect_ast_nodes(node, out: list[dict]) -> None:
    if isinstance(node, dict):
        if "type" in node:
            out.append(node)
        for value in node.values():
            collect_ast_nodes(value, out)
    elif isinstance(node, list):
        for value in node:
            collect_ast_nodes(value, out)


def check_ast_json_positions(data: dict, expectations: list[dict]) -> tuple[bool, str]:
    nodes: list[dict] = []
    collect_ast_nodes(data.get("root", {}), nodes)
    if not nodes:
        return False, "AST JSON has no nodes under 'root'"

    for case in expectations:
        match = case["match"]
        desc = ", ".join(f"{k}={v}" for k, v in match.items())
        found = [n for n in nodes if all(n.get(k) == v for k, v in match.items())]
        if len(found) != 1:
            return False, f"expected exactly one node matching ({desc}), found {len(found)}"
        node = found[0]
        for key, expected in case["expect"].items():
            actual = node.get(key)
            if actual != expected:
                return False, f"node ({desc}): {key} is {actual}, expected {expected}"

    return True, ""


def check_ast_json_references(data: dict, expectations: dict) -> tuple[bool, str]:
    reference_index = data.get("referenceIndex")
    if not isinstance(reference_index, dict):
        return False, "AST JSON has no 'referenceIndex' object"
    if reference_index.get("format") != "bwsl.references.v1":
        return False, f"unexpected reference format {reference_index.get('format')!r}"
    if reference_index.get("unit") != data.get("sourceFile"):
        return False, "reference IDs are not scoped by the AST JSON sourceFile"
    if reference_index.get("nodeIdFormat") != "TYPE:index":
        return False, "reference index does not advertise TYPE:index node IDs"

    symbols = reference_index.get("symbols")
    references = reference_index.get("references")
    if not isinstance(symbols, list) or not isinstance(references, list):
        return False, "reference index symbols/references must be arrays"

    symbol_ids = [symbol.get("id") for symbol in symbols if isinstance(symbol, dict)]
    if len(symbol_ids) != len(symbols) or any(not value for value in symbol_ids):
        return False, "every semantic symbol must have a non-empty ID"
    if len(symbol_ids) != len(set(symbol_ids)):
        return False, "semantic symbol IDs are not unique"
    stable_ids = [symbol["stableId"] for symbol in symbols if symbol.get("stableId")]
    if len(stable_ids) != len(set(stable_ids)):
        return False, "externally addressable semantic stable IDs are not unique"

    # Validate occurrence endpoints too, including exported synthetic IDs.
    occurrence_ids: set[str] = set()

    def collect_ids(value):
        if isinstance(value, dict):
            if isinstance(value.get("id"), str):
                occurrence_ids.add(value["id"])
            for child in value.values():
                collect_ids(child)
        elif isinstance(value, list):
            for child in value:
                collect_ids(child)

    collect_ids(data.get("modules", []))
    collect_ids(data.get("pipelines", []))

    reference_keys: list[tuple[str, str, str]] = []
    for reference in references:
        if not isinstance(reference, dict):
            return False, "every semantic reference must be an object"
        key = (reference.get("from"), reference.get("to"), reference.get("role"))
        if any(not value for value in key):
            return False, f"semantic reference has an empty field: {reference}"
        if key[0] not in occurrence_ids and key[0] not in symbol_ids:
            return False, f"semantic reference source {key[0]!r} is not exported"
        if key[1] not in symbol_ids:
            return False, f"semantic reference target {key[1]!r} is not a symbol"
        reference_keys.append(key)
    if len(reference_keys) != len(set(reference_keys)):
        return False, "semantic references contain duplicate from/to/role records"

    for case in expectations.get("symbols", []):
        match = case["match"]
        description = ", ".join(f"{key}={value}" for key, value in match.items())
        found = [
            symbol for symbol in symbols
            if all(symbol.get(key) == value for key, value in match.items())
        ]
        if len(found) != 1:
            return False, f"expected exactly one symbol matching ({description}), found {len(found)}"
        for key, expected in case.get("expect", {}).items():
            actual = found[0].get(key)
            if actual != expected:
                return False, f"symbol ({description}): {key} is {actual!r}, expected {expected!r}"

    for case in expectations.get("references", []):
        found = [
            reference for reference in references
            if reference.get("to") == case["to"]
            and reference.get("role") == case["role"]
            and reference.get("from", "").startswith(case.get("from_prefix", ""))
        ]
        if not found:
            return False, (
                f"missing {case['role']!r} reference to {case['to']!r} "
                f"from {case.get('from_prefix', '')!r}"
            )

    return True, ""


def find_metal_outputs(output_dir: Path, test_name: str) -> list[Path]:
    files = {path for path in output_dir.glob(f"{test_name}*.metal") if output_belongs_to_test(path, test_name)}
    exact = output_dir / f"{test_name}.metal"
    if exact.exists():
        files.add(exact)
    return sorted(files)


def output_belongs_to_test(path: Path, test_name: str) -> bool:
    name = path.name
    if not name.startswith(test_name):
        return False
    if len(name) > len(test_name) and name[len(test_name)] not in "._":
        return False

    for other in KNOWN_TEST_STEMS:
        if other == test_name or len(other) <= len(test_name):
            continue
        if not name.startswith(other):
            continue
        if len(name) == len(other) or name[len(other)] in "._":
            return False

    return True


def filter_test_outputs(paths, test_name: str) -> list[Path]:
    return sorted(path for path in paths if output_belongs_to_test(path, test_name))


def find_stage_outputs(output_dir: Path, test_name: str, stage: str, suffix: str) -> list[Path]:
    if suffix in ("glsl", "gles"):
        files = filter_test_outputs(output_dir.glob(f"{test_name}*.{suffix}.{stage}"), test_name)
        if files:
            return files
        files = filter_test_outputs(output_dir.glob(f"{test_name}_*_{stage}.{suffix}"), test_name)
        if files:
            return files
        return filter_test_outputs(output_dir.glob(f"{test_name}*.{stage}"), test_name)

    if suffix == "internals.json":
        new_pattern = f"{test_name}*.{stage}.internals.json"
        legacy_pattern = f"{test_name}_*_{stage}.internals.json"
    else:
        new_pattern = f"{test_name}*.{stage}.{suffix}"
        legacy_pattern = f"{test_name}_*_{stage}.{suffix}"

    files = filter_test_outputs(output_dir.glob(new_pattern), test_name)
    if files:
        return files
    return filter_test_outputs(output_dir.glob(legacy_pattern), test_name)


def find_spirv_outputs(output_dir: Path, test_name: str) -> list[Path]:
    files = {path for path in output_dir.glob(f"{test_name}*.spv") if output_belongs_to_test(path, test_name)}
    return sorted(files)


def run_variant_dump(bwslc: Path, root: Path, test_file: Path, modules_dir: Path,
                     extra_args: list[str] | None = None) -> tuple[bool, dict | None, str]:
    args = [
        str(bwslc),
        str(test_file),
        "-modules",
        str(modules_dir),
        "-dump-variant-space",
    ]
    if extra_args:
        args.extend(extra_args)
    result = run_command(args, cwd=root)
    if result.returncode != 0:
        return False, None, result.stdout.strip() or f"variant dump exited with code {result.returncode}"
    try:
        return True, json.loads(result.stdout), ""
    except json.JSONDecodeError as exc:
        return False, None, f"invalid variant reflection JSON: {exc}"


def check_variant_reflection(data: dict, expected_declared: dict[str, tuple[str, str]],
                             expected_implicit: set[str],
                             expected_selected: dict[str, str]) -> tuple[bool, str]:
    declared = {entry["name"]: entry for entry in data.get("declared", [])}
    implicit = {entry["name"]: entry for entry in data.get("implicit", [])}
    selected = {entry["name"]: entry for entry in data.get("selected", [])}

    for name, (type_name, default_value) in expected_declared.items():
        entry = declared.get(name)
        if entry is None:
            return False, f"missing declared variant '{name}'"
        if entry.get("type") != type_name:
            return False, f"declared variant '{name}' has type '{entry.get('type')}', expected '{type_name}'"
        if entry.get("default") != default_value:
            return False, f"declared variant '{name}' has default '{entry.get('default')}', expected '{default_value}'"

    for name in expected_implicit:
        if name not in implicit:
            return False, f"missing implicit variant '{name}'"

    for name, expected_value in expected_selected.items():
        entry = selected.get(name)
        if entry is None:
            return False, f"missing selected variant '{name}'"
        if entry.get("value") != expected_value:
            return False, f"selected variant '{name}' has value '{entry.get('value')}', expected '{expected_value}'"

    return True, ""


def compile_variant_outputs(bwslc: Path, root: Path, test_file: Path, modules_dir: Path,
                            output_dir: Path,
                            extra_args: list[str] | None = None) -> subprocess.CompletedProcess[str]:
    shutil.rmtree(output_dir, ignore_errors=True)
    output_dir.mkdir(parents=True, exist_ok=True)
    args = [
        str(bwslc),
        str(test_file),
        "-o",
        str(output_dir),
        "-modules",
        str(modules_dir),
        "-all",
        "-internals",
    ]
    if extra_args:
        args.extend(extra_args)
    return run_command(args, cwd=root)


def find_variant_stage_file(output_dir: Path, test_name: str, stage: str, suffix: str) -> tuple[Path | None, str]:
    matches = find_stage_outputs(output_dir, test_name, stage, suffix)
    if not matches:
        return None, f"missing {stage}.{suffix} output"
    if len(matches) > 1:
        names = ", ".join(path.name for path in matches)
        return None, f"expected one {stage}.{suffix} output, found: {names}"
    return matches[0], ""


def check_text_patterns(label: str, text: str,
                        contains: list[str] | None = None,
                        not_contains: list[str] | None = None) -> tuple[bool, str]:
    for pattern in contains or []:
        if pattern not in text:
            return False, f"{label} missing '{pattern}'"
    for pattern in not_contains or []:
        if pattern in text:
            return False, f"{label} unexpectedly contains '{pattern}'"
    return True, ""


def check_pattern_counts(label: str, text: str,
                         count_at_least: dict[str, int] | None = None,
                         count_exactly: dict[str, int] | None = None) -> tuple[bool, str]:
    for pattern, expected in (count_at_least or {}).items():
        actual = text.count(pattern)
        if actual < expected:
            return False, f"{label} contains '{pattern}' {actual} times, expected at least {expected}"
    for pattern, expected in (count_exactly or {}).items():
        actual = text.count(pattern)
        if actual != expected:
            return False, f"{label} contains '{pattern}' {actual} times, expected exactly {expected}"
    return True, ""


def find_stage_file(output_dir: Path, test_name: str, stage: str, suffix: str) -> tuple[Path | None, str]:
    matches = find_stage_outputs(output_dir, test_name, stage, suffix)
    if not matches:
        return None, f"missing {stage}.{suffix} output"
    if len(matches) > 1:
        names = ", ".join(path.name for path in matches)
        return None, f"expected one {stage}.{suffix} output, found: {names}"
    return matches[0], ""


def find_text_golden_files(golden_dir: Path, test_name: str) -> list[Path]:
    return sorted(
        path for path in golden_dir.glob(f"{test_name}*.*")
        if path.suffix in TEXT_GOLDEN_SUFFIXES and output_belongs_to_test(path, test_name)
    )


def check_translation_expectations(output_dir: Path, test_name: str,
                                   stage_expectations: dict[str, dict]) -> tuple[bool, str]:
    for stage, expectations in stage_expectations.items():
        texts: dict[str, str] = {}

        for key in ("metal", "hlsl", "glsl", "gles", "wgsl"):
            if any(name.startswith(f"{key}_") for name in expectations):
                path, message = find_stage_file(output_dir, test_name, stage, key)
                if path is None:
                    return False, f"{stage}: {message}"
                texts[key] = path.read_text(encoding="utf-8")

        spirv_dis_available = has_spirv_dis_tooling()
        if any(name.startswith("ir_") or name.startswith("spirv_") for name in expectations):
            path, message = find_stage_file(output_dir, test_name, stage, "internals.json")
            if path is None:
                return False, f"{stage}: {message}"
            data = json.loads(path.read_text(encoding="utf-8"))
            texts["ir"] = data.get("ir", "")
            if spirv_dis_available:
                texts["spirv"] = data.get("spirv_dis", "")

        for key, label in (
            ("ir", "IR"),
            ("spirv", "SPIR-V"),
            ("metal", "Metal"),
            ("hlsl", "HLSL"),
            ("glsl", "GLSL"),
            ("gles", "GLES"),
            ("wgsl", "WGSL"),
        ):
            if key not in texts:
                continue

            ok, message = check_text_patterns(
                f"{stage} {label}",
                texts[key],
                expectations.get(f"{key}_contains"),
                expectations.get(f"{key}_not_contains"),
            )
            if not ok:
                return False, message

            ok, message = check_pattern_counts(
                f"{stage} {label}",
                texts[key],
                expectations.get(f"{key}_count_at_least"),
                expectations.get(f"{key}_count_exactly"),
            )
            if not ok:
                return False, message

    return True, ""


def compare_text_golden(generated_file: Path, golden_file: Path,
                        update_golden: bool, verbose: bool) -> tuple[str, str | None]:
    if update_golden:
        shutil.copyfile(generated_file, golden_file)
        return "updated", None

    generated_text = generated_file.read_text(encoding="utf-8")
    golden_text = golden_file.read_text(encoding="utf-8")
    if generated_text == golden_text:
        return "matched", None

    if not verbose:
        return "differ", None

    diff_lines = difflib.unified_diff(
        golden_text.splitlines(),
        generated_text.splitlines(),
        fromfile=str(golden_file),
        tofile=str(generated_file),
        lineterm="",
    )
    return "differ", "\n".join(list(diff_lines)[:20])


def run_metal_compile(metal_file: Path, module_cache_dir: Path) -> subprocess.CompletedProcess[str]:
    module_cache_dir.mkdir(parents=True, exist_ok=True)
    return run_command(
        [
            "xcrun",
            "-sdk",
            "macosx",
            "metal",
            "-fmodules-cache-path=" + str(module_cache_dir),
            "-c",
            str(metal_file),
            "-o",
            os.devnull,
        ]
    )


def run_hlsl_compile(hlsl_file: Path) -> subprocess.CompletedProcess[str]:
    stage = stage_from_filename(hlsl_file) or "frag"
    profile = HLSL_PROFILE[stage]
    return run_command(
        [
            DXC,
            "-T",
            profile,
            "-E",
            "main",
            str(hlsl_file),
            "-Fo",
            os.devnull,
        ]
    )


def run_glslang_compile(glsl_file: Path) -> subprocess.CompletedProcess[str]:
    stage = stage_from_filename(glsl_file) or "frag"
    return run_command(
        [
            "glslangValidator",
            "-S",
            GLSLANG_STAGE[stage],
            str(glsl_file),
        ]
    )


def find_backend_outputs(output_dir: Path, test_name: str, ext: str) -> list[Path]:
    if ext in ("glsl", "gles"):
        files = {
            path
            for stage in STAGE_SUFFIXES
            for path in output_dir.glob(f"{test_name}*.{ext}.{stage}")
            if output_belongs_to_test(path, test_name)
        }
        if files:
            return sorted(files)
        files = {
            path
            for stage in STAGE_SUFFIXES
            for path in output_dir.glob(f"{test_name}*.{stage}")
            if output_belongs_to_test(path, test_name)
        }
        return sorted(files)

    files = {path for path in output_dir.glob(f"{test_name}*.{ext}") if output_belongs_to_test(path, test_name)}
    exact = output_dir / f"{test_name}.{ext}"
    if exact.exists():
        files.add(exact)
    return sorted(files)


def check_wave_operations(output_dir: Path) -> tuple[bool, str]:
    expectations = [
        ("wave_operations_WaveReductions.comp.internals.json", "wave_operations_pass0_comp.internals.json", [
            "OpGroupNonUniformFAdd",
            "OpGroupNonUniformFMul",
            "OpGroupNonUniformFMin",
            "OpGroupNonUniformFMax",
            "OpGroupNonUniformAll",
            "OpGroupNonUniformAny",
            "OpGroupNonUniformBroadcast",
        ]),
        ("wave_operations_WaveCommunication.comp.internals.json", "wave_operations_pass1_comp.internals.json", [
            "OpGroupNonUniformFAdd",
            "OpGroupNonUniformFMin",
            "OpGroupNonUniformFMax",
            "OpGroupNonUniformAll",
            "OpGroupNonUniformBroadcast",
        ]),
        ("wave_operations_WaveConditional.comp.internals.json", "wave_operations_pass2_comp.internals.json", [
            "OpGroupNonUniformFAdd",
            "OpGroupNonUniformFMin",
            "OpGroupNonUniformFMax",
            "OpGroupNonUniformAll",
            "OpGroupNonUniformAny",
            "OpGroupNonUniformBroadcast",
        ]),
    ]

    if not has_spirv_dis_tooling():
        return True, ""

    for file_name, legacy_file_name, patterns in expectations:
        path = output_dir / file_name
        if not path.exists():
            path = output_dir / legacy_file_name
        if not path.exists():
            return False, f"missing {file_name}"

        data = json.loads(path.read_text(encoding="utf-8"))
        spirv = data.get("spirv_dis", "")
        for pattern in patterns:
            if pattern not in spirv:
                return False, f"{file_name} missing '{pattern}'"

    return True, ""


def check_variant_specialization(output_dir: Path, test_name: str, expectations: dict[str, list[str]]) -> tuple[bool, str]:
    vert_metal_path, message = find_variant_stage_file(output_dir, test_name, "vert", "metal")
    if vert_metal_path is None:
        return False, message
    vert_hlsl_path, message = find_variant_stage_file(output_dir, test_name, "vert", "hlsl")
    if vert_hlsl_path is None:
        return False, message
    frag_metal_path, message = find_variant_stage_file(output_dir, test_name, "frag", "metal")
    if frag_metal_path is None:
        return False, message
    frag_hlsl_path, message = find_variant_stage_file(output_dir, test_name, "frag", "hlsl")
    if frag_hlsl_path is None:
        return False, message
    vert_internals_path, message = find_variant_stage_file(output_dir, test_name, "vert", "internals.json")
    if vert_internals_path is None:
        return False, message
    frag_internals_path, message = find_variant_stage_file(output_dir, test_name, "frag", "internals.json")
    if frag_internals_path is None:
        return False, message

    vert_metal = vert_metal_path.read_text(encoding="utf-8")
    vert_hlsl = vert_hlsl_path.read_text(encoding="utf-8")
    frag_metal = frag_metal_path.read_text(encoding="utf-8")
    frag_hlsl = frag_hlsl_path.read_text(encoding="utf-8")
    vert_internals = json.loads(vert_internals_path.read_text(encoding="utf-8"))
    frag_internals = json.loads(frag_internals_path.read_text(encoding="utf-8"))

    spirv_dis_available = has_spirv_dis_tooling()
    frag_spirv_dis = frag_internals.get("spirv_dis", "") if spirv_dis_available else ""
    checks = [
        ("vertex metal", vert_metal, expectations.get("vert_metal_contains"), expectations.get("vert_metal_not_contains")),
        ("vertex hlsl", vert_hlsl, expectations.get("vert_hlsl_contains"), expectations.get("vert_hlsl_not_contains")),
        ("fragment metal", frag_metal, expectations.get("frag_metal_contains"), expectations.get("frag_metal_not_contains")),
        ("fragment hlsl", frag_hlsl, expectations.get("frag_hlsl_contains"), expectations.get("frag_hlsl_not_contains")),
        ("vertex ir", vert_internals.get("ir", ""), expectations.get("vert_ir_contains"), expectations.get("vert_ir_not_contains")),
        ("fragment ir", frag_internals.get("ir", ""), expectations.get("frag_ir_contains"), expectations.get("frag_ir_not_contains")),
        ("fragment spirv", frag_spirv_dis, expectations.get("frag_spirv_contains") if spirv_dis_available else None, expectations.get("frag_spirv_not_contains") if spirv_dis_available else None),
    ]

    for label, text, contains, not_contains in checks:
        ok, message = check_text_patterns(label, text, contains, not_contains)
        if not ok:
            return False, message

    return True, ""


def equiv_runner_path(root: Path) -> Path:
    return root / "build" / ("equiv_runner.exe" if os.name == "nt" else "equiv_runner")


_HLSL_PROFILE = {"comp": "cs_6_0", "vert": "vs_6_0", "frag": "ps_6_0"}
_GLSL_STAGE = {"comp": "comp", "vert": "vert", "frag": "frag"}


_HLSL_TEXTURE_DECL_RE = re.compile(
    r'^(\s*)(Texture\w+(?:<[^>]+>)?\s+\S+\s*:\s*register\(t(\d+)\)\s*;)\s*$')
_HLSL_SAMPLER_DECL_RE = re.compile(
    r'^(\s*)(SamplerState\s+\S+\s*:\s*register\(s\d+\)\s*;)\s*$')


def _combine_hlsl_image_samplers(src: str) -> str:
    """Pair adjacent Texture2D / SamplerState declarations into one combined
    image sampler descriptor via [[vk::combinedImageSampler]] + vk::binding.

    SPIRV-Cross emits HLSL with a Texture2D and SamplerState per BWSL
    sampler2D resource, each on its own register (t/s). Without annotations
    dxc would place both at the same binding slot on set 0 (illegal) or at
    different binding spaces depending on shift flags. By merging them into
    a single COMBINED_IMAGE_SAMPLER at the original texture binding, the
    re-emitted SPIR-V matches the native BWSL and GLSL layouts so the same
    Vulkan descriptor set works across all three backends.
    """
    lines = src.split('\n')
    out: list[str] = []
    i = 0
    n = len(lines)
    while i < n:
        tm = _HLSL_TEXTURE_DECL_RE.match(lines[i])
        if tm:
            j = i + 1
            while j < n and lines[j].strip() == '':
                j += 1
            sm = _HLSL_SAMPLER_DECL_RE.match(lines[j]) if j < n else None
            if sm:
                binding = tm.group(3)
                attr = f'[[vk::combinedImageSampler]][[vk::binding({binding}, 0)]]'
                out.append(f'{tm.group(1)}{attr} {tm.group(2)}')
                for k in range(i + 1, j):
                    out.append(lines[k])
                out.append(f'{sm.group(1)}{attr} {sm.group(2)}')
                i = j + 1
                continue
        out.append(lines[i])
        i += 1
    return '\n'.join(out)


def convert_hlsl_to_spirv(hlsl_file: Path, out_spv: Path,
                          stage: str = "comp", sampler_base: int = 0) -> tuple[bool, str]:
    profile = _HLSL_PROFILE.get(stage)
    if profile is None:
        return False, f"unsupported stage for dxc: {stage}"

    src = hlsl_file.read_text(encoding="utf-8")
    # DXC disallows vk::combinedImageSampler on array declarations.
    # Preserve the HLSL arrays and place the sampler registers in a
    # separate range matching the Vulkan test runner.
    patched = src if sampler_base else _combine_hlsl_image_samplers(src)
    input_path = hlsl_file
    if patched != src:
        input_path = hlsl_file.with_suffix(hlsl_file.suffix + ".vk")
        input_path.write_text(patched, encoding="utf-8")

    # An explicitly selected standalone optimizer bypasses DXC's bundled
    # SPIRV-Tools optimizer. DXIL validation still uses normal optimization.
    # DX layout uses the tail of a cbuffer array's last row. BWSL puts
    # unused padding fields there to keep subsequent DXIL offsets correct.
    # Vulkan reserves the entire row, so remove dead members after lowering
    # aggregate copies. Live fields retain their original Offset decorations.
    strip_padding = "bwsl_pad" in src
    dxc_options = ["-O0"] if HLSL_SPIRV_OPT else (
        ["-Oconfig=-O,--eliminate-dead-members"] if strip_padding else [])
    if sampler_base:
        dxc_options.extend(["-fvk-s-shift", str(sampler_base), "0"])
    unoptimized = out_spv.with_suffix(".unoptimized.spv") if HLSL_SPIRV_OPT else out_spv
    result = run_command([
        DXC, "-spirv", "-T", profile, "-E", "main",
        "-fvk-use-dx-layout", "-fspv-target-env=vulkan1.1",
        *dxc_options,
        str(input_path), "-Fo", str(unoptimized),
    ])
    if result.returncode != 0:
        return False, result.stdout.strip() or f"DXC exited with code {result.returncode}"
    if HLSL_SPIRV_OPT:
        options = ["-O", "--eliminate-dead-members"] if strip_padding else ["-O"]
        result = run_command([HLSL_SPIRV_OPT, *options, str(unoptimized), "-o", str(out_spv)])
        if result.returncode != 0:
            return False, result.stdout.strip() or f"spirv-opt exited with code {result.returncode}"
    return True, ""


def convert_glsl_to_spirv(glsl_file: Path, out_spv: Path,
                          stage: str = "comp") -> tuple[bool, str]:
    gstage = _GLSL_STAGE.get(stage)
    if gstage is None:
        return False, f"unsupported stage for glslangValidator: {stage}"

    # BWSL's GLSL emission targets desktop-GL semantics (gl_VertexID /
    # gl_InstanceID), but compiling to Vulkan SPIR-V with -V requires
    # gl_VertexIndex / gl_InstanceIndex. For vertex/fragment stages, patch
    # the source on the fly. Compute shaders use gl_GlobalInvocationID which
    # is unchanged between GL and Vulkan, so no substitution is needed.
    input_path = glsl_file
    if stage in ("vert", "frag"):
        src = glsl_file.read_text(encoding="utf-8")
        patched = src.replace("gl_VertexID", "gl_VertexIndex") \
                     .replace("gl_InstanceID", "gl_InstanceIndex")
        if patched != src:
            input_path = glsl_file.with_suffix(glsl_file.suffix + ".vk")
            input_path.write_text(patched, encoding="utf-8")

    result = run_command([
        "glslangValidator", "-V", "--target-env", "vulkan1.1", "-S", gstage,
        str(input_path), "-o", str(out_spv),
    ])
    if result.returncode != 0:
        return False, result.stdout.strip()
    return True, ""


def pack_input_values(spec: dict, out_path: Path) -> None:
    values = spec["input_values"]
    itype = spec.get("input_type", "float")
    out_path.write_bytes(values_to_bytes(itype, values))


def values_to_bytes(itype: str, values: list) -> bytes:
    import struct
    if itype == "bytes":
        return bytes(int(v) & 0xFF for v in values)
    fmt_char = {"float": "f", "int": "i", "uint": "I"}.get(itype)
    if fmt_char is None:
        raise ValueError(f"unsupported value type: {itype}")
    return struct.pack(f"{len(values)}{fmt_char}", *values)


def pack_values(itype: str, values: list, out_path: Path) -> None:
    """Generic typed-value packer (float/int/uint) for raster resources."""
    out_path.write_bytes(values_to_bytes(itype, values))


def dispatch_raster(runner: Path, vert_spv: Path, frag_spv: Path,
                    output_bin: Path, spec: dict,
                    resource_bins: list[tuple[str, int, Path]] | None = None,
                    texture_bins: list[tuple[Path, int, int, int]] | None = None,
                    sampler_base: int = 0,
                    depth_output_bin: Path | None = None,
                    vbo_spec: tuple[Path, int, int, list[tuple[int, str, int]]]
                                | None = None
                    ) -> tuple[bool, str]:
    """Run the raster equivalence dispatcher.

    resource_bins: list of (kind, binding, path) tuples, where kind is one of
    "ssbo" or "ubo". Each contributes an upload of `path` into the matching
    descriptor binding, visible to both vertex and fragment stages.

    texture_bins: list of (path, width, height, binding) tuples. Each texture
    is uploaded as an RGBA8_UNORM 2D image, with a nearest-clamp sampler.
    Repeated bindings populate consecutive descriptor array elements.
    A nonzero sampler_base separates the samplers from the images.

    depth_output_bin: optional path for float32 depth-buffer readback when
    the spec enables depth testing.

    vbo_spec: optional (path, vertex_count, stride, attribs) tuple; attribs
    is a list of (location, format_name, offset). When provided, enables
    interleaved vertex-buffer input instead of the fullscreen-triangle path.
    """
    args = [
        str(runner),
        "--raster",
        "--vert-spirv", str(vert_spv),
        "--frag-spirv", str(frag_spv),
        "--width", str(spec["width"]),
        "--height", str(spec["height"]),
        "--output", str(output_bin),
        "--output-size", str(spec["output_size"]),
        "--set", str(spec.get("descriptor_set", 1)),
    ]
    mrt = int(spec.get("mrt", 1))
    if mrt != 1:
        args += ["--raster-mrt", str(mrt)]
    if spec.get("depth"):
        args += ["--raster-depth"]
        if depth_output_bin is not None:
            args += ["--raster-depth-output", str(depth_output_bin)]
    if vbo_spec is not None:
        vbo_path, vcount, stride, attribs = vbo_spec
        args += ["--raster-vbo", str(vbo_path), str(vcount), str(stride)]
        for loc, fmt, off in attribs:
            args += ["--raster-vbo-attr", str(loc), fmt, str(off)]
    for kind, binding, path in (resource_bins or []):
        flag = "--raster-ssbo" if kind == "ssbo" else "--raster-ubo"
        args += [flag, str(path), str(binding)]
    if sampler_base:
        args += ["--raster-sampler-base", str(sampler_base)]
    for path, width, height, binding in (texture_bins or []):
        args += ["--raster-tex2d", str(path), str(width), str(height),
                 str(binding)]
    result = run_command(args)
    if result.returncode != 0:
        return False, result.stdout.strip()
    return True, ""


def dispatch_equiv(runner: Path, spv_files: list[Path], output_bin: Path,
                   spec: dict, input_bin: Path | None) -> tuple[bool, str]:
    # Per-pass groups: spec["passes"][i]["groups"] for multi-pass; otherwise
    # a single entry from spec["groups"] applied to the sole pass.
    pass_specs = spec.get("passes")
    if pass_specs is None:
        pass_specs = [{"groups": spec.get("groups", [1, 1, 1])}]
    if len(pass_specs) != len(spv_files):
        return False, (f"spec has {len(pass_specs)} passes but "
                       f"{len(spv_files)} spv files were found")

    args = [
        str(runner),
        "--output", str(output_bin),
        "--output-size", str(spec["output_size"]),
        "--output-binding", str(spec.get("output_binding", 0)),
        "--set", str(spec.get("descriptor_set", 1)),
    ]
    if input_bin is not None:
        args += [
            "--input", str(input_bin),
            "--input-binding", str(spec.get("input_binding", 0)),
        ]
    for spv, ps in zip(spv_files, pass_specs):
        g = ps.get("groups", [1, 1, 1])
        args += [
            "--pass-spirv", str(spv),
            "--pass-groups", str(g[0]), str(g[1]), str(g[2]),
        ]
    result = run_command(args)
    if result.returncode != 0:
        return False, result.stdout.strip()
    return True, ""


def missing_equivalence_backends(spec: dict, available) -> list[str]:
    """All requested output paths must execute, unless a spec opts out explicitly."""
    required = set(spec.get("required_backends", ["spirv", "hlsl", "glsl"]))
    return sorted(required - set(available))


def run_raster_equiv_test(test_name: str, test_out: Path, spec: dict,
                          runner: Path, verbose: bool,
                          spirv_val: bool = False) -> bool:
    """Dispatch a single raster-mode equivalence test across backends.

    Expects a single-pass pipeline with a vertex + fragment stage. Looks for
    native SPIR-V, HLSL, and GLSL outputs using the compiler's stage suffixes.
    """
    native_vert = find_stage_outputs(test_out, test_name, "vert", "spv")
    native_frag = find_stage_outputs(test_out, test_name, "frag", "spv")
    if len(native_vert) != 1 or len(native_frag) != 1:
        print(f"[{RED}FAIL{NC}] {test_name} (raster: need exactly 1 vert/frag pair, got "
              f"{len(native_vert)}/{len(native_frag)})")
        return False

    if spirv_val:
        for label, spv in (("native vert", native_vert[0]),
                           ("native frag", native_frag[0])):
            ok_v, msg_v = validate_spirv(spv)
            if not ok_v:
                print(f"[{RED}FAIL{NC}] {test_name} ({label} spirv-val)")
                print(f"       {msg_v}")
                return False

    try:
        textures = raster_textures(spec)
    except (ValueError, KeyError) as error:
        print(f"[{RED}FAIL{NC}] {test_name} ({error})")
        return False
    # BWSL has 32 resource slots. Keep DXC's separate sampler bindings
    # above all of them for raster cases with descriptor arrays.
    hlsl_sampler_base = 32 if any("array_index" in tex for tex in textures) else 0

    # Backend -> (vert_spv_path, frag_spv_path) pair.
    backends: dict[str, tuple[Path, Path]] = {
        "spirv": (native_vert[0], native_frag[0]),
    }

    for cross_name, vert_suffix, frag_suffix, converter, stage_vert, stage_frag in (
        ("hlsl", "hlsl", "hlsl", convert_hlsl_to_spirv, "vert", "frag"),
        ("glsl", "glsl", "glsl", convert_glsl_to_spirv, "vert", "frag"),
    ):
        vert_src = find_stage_outputs(test_out, test_name, "vert", vert_suffix)
        frag_src = find_stage_outputs(test_out, test_name, "frag", frag_suffix)
        if len(vert_src) != 1 or len(frag_src) != 1:
            if verbose:
                print(f"       {YELLOW}{cross_name.upper()} raster skipped{NC}: "
                      f"vert={len(vert_src)} frag={len(frag_src)}")
            continue
        vert_spv = test_out / f"{test_name}_{cross_name}_vert.spv"
        frag_spv = test_out / f"{test_name}_{cross_name}_frag.spv"
        options = {"sampler_base": hlsl_sampler_base} if cross_name == "hlsl" else {}
        ok_v, msg_v = converter(vert_src[0], vert_spv, stage=stage_vert, **options)
        if not ok_v:
            if verbose:
                print(f"       {YELLOW}{cross_name.upper()} vert -> SPIR-V skipped{NC}: {msg_v}")
            continue
        ok_f, msg_f = converter(frag_src[0], frag_spv, stage=stage_frag, **options)
        if not ok_f:
            if verbose:
                print(f"       {YELLOW}{cross_name.upper()} frag -> SPIR-V skipped{NC}: {msg_f}")
            continue
        if spirv_val:
            ok_vv, msg_vv = validate_spirv(vert_spv)
            ok_fv, msg_fv = validate_spirv(frag_spv)
            if not (ok_vv and ok_fv):
                print(f"[{RED}FAIL{NC}] {test_name} ({cross_name} spirv-val)")
                if not ok_vv: print(f"       vert: {msg_vv}")
                if not ok_fv: print(f"       frag: {msg_fv}")
                return False
        backends[cross_name] = (vert_spv, frag_spv)

    missing = missing_equivalence_backends(spec, backends)
    if missing:
        print(f"[{RED}FAIL{NC}] {test_name} "
              f"(missing required backend(s): {', '.join(missing)})")
        return False

    # Materialize raster resource bindings (SSBO / UBO) if requested. The same
    # on-disk buffer is reused by every backend since contents are identical.
    resource_bins: list[tuple[str, int, Path]] = []
    for i, res in enumerate(spec.get("resources", [])):
        kind = res.get("kind", "ssbo")
        binding = int(res["binding"])
        if "values" in res:
            res_path = test_out / f"{test_name}_res{i}.bin"
            pack_values(res.get("type", "float"), res["values"], res_path)
        elif "bytes_path" in res:
            res_path = Path(res["bytes_path"])
        else:
            print(f"[{RED}FAIL{NC}] {test_name} (resource {i} has no values/bytes_path)")
            return False
        resource_bins.append((kind, binding, res_path))

    # Materialize raster textures. Accepts RGBA8 pixel data either as raw
    # bytes, as a list of [r,g,b,a] quads in 0..255, or as "values" of length
    # width*height*4 in 0..255. Upload the same pixels on every backend.
    texture_bins: list[tuple[Path, int, int, int]] = []
    for i, tex in enumerate(textures):
        binding = int(tex["binding"])
        w = int(tex["width"])
        h = int(tex["height"])
        tex_path = test_out / f"{test_name}_tex{i}.bin"
        expected = w * h * 4
        data: bytes
        if "values" in tex:
            vs = tex["values"]
            data = bytes(int(v) & 0xFF for v in vs)
        elif "pixels" in tex:
            flat: list[int] = []
            for px in tex["pixels"]:
                if len(px) != 4:
                    print(f"[{RED}FAIL{NC}] {test_name} (texture {i} pixel "
                          f"must be [r,g,b,a])")
                    return False
                flat.extend(int(c) & 0xFF for c in px)
            data = bytes(flat)
        elif "bytes_path" in tex:
            data = Path(tex["bytes_path"]).read_bytes()
        elif "fill" in tex:
            fill = tex["fill"]
            if len(fill) != 4:
                print(f"[{RED}FAIL{NC}] {test_name} (texture {i} fill must "
                      f"be [r,g,b,a])")
                return False
            data = bytes([int(c) & 0xFF for c in fill]) * (w * h)
        else:
            print(f"[{RED}FAIL{NC}] {test_name} (texture {i} has no "
                  f"values/pixels/bytes_path/fill)")
            return False
        if len(data) != expected:
            print(f"[{RED}FAIL{NC}] {test_name} (texture {i} size "
                  f"{len(data)} != {expected} for {w}x{h} RGBA8)")
            return False
        tex_path.write_bytes(data)
        texture_bins.append((tex_path, w, h, binding))

    # Materialize an optional interleaved vertex buffer. The spec shape is:
    #   "vertices": {
    #      "stride": <bytes per vertex>,
    #      "attributes": [{"location": 0, "format": "R32G32B32_SFLOAT",
    #                      "offset": 0}, ...],
    #      "data": [<flat list of typed components per vertex>]   OR
    #      "bytes_path": "<path to prebuilt VBO file>"
    #   }
    # We pack "data" as an interleaved raw byte blob according to each
    # attribute's format; the Vulkan runner treats it as opaque bytes.
    vbo_spec = None
    verts = spec.get("vertices")
    if verts is not None:
        import struct
        stride = int(verts["stride"])
        attrs = verts.get("attributes", [])
        attrib_tuples: list[tuple[int, str, int]] = [
            (int(a["location"]), a["format"], int(a["offset"]))
            for a in attrs
        ]
        vbo_path = test_out / f"{test_name}_vbo.bin"
        if "bytes_path" in verts:
            vbo_path = Path(verts["bytes_path"])
            vcount = int(verts["count"])
        elif "data" in verts:
            # `data` is a list-of-lists: one entry per vertex, each vertex a
            # flat list of per-attribute components in attribute order. E.g.
            # for [pos3, color3] stride=24, a vertex is [x,y,z,r,g,b].
            rows = verts["data"]
            if not rows:
                print(f"[{RED}FAIL{NC}] {test_name} (vertices.data is empty)")
                return False
            # Determine the struct pack char for each attribute.
            fmt_to_pack = {
                "R32_SFLOAT": ("f", 1),
                "R32G32_SFLOAT": ("f", 2),
                "R32G32B32_SFLOAT": ("f", 3),
                "R32G32B32A32_SFLOAT": ("f", 4),
                "R32_SINT": ("i", 1),
                "R32_UINT": ("I", 1),
                "R32G32_UINT": ("I", 2),
                "R32G32B32_UINT": ("I", 3),
                "R32G32B32A32_UINT": ("I", 4),
            }
            packers: list[tuple[str, int, int]] = []
            for a in attrs:
                p = fmt_to_pack.get(a["format"])
                if p is None:
                    print(f"[{RED}FAIL{NC}] {test_name} "
                          f"(unsupported vertex format {a['format']})")
                    return False
                packers.append((p[0], p[1], int(a["offset"])))
            buf = bytearray(stride * len(rows))
            for vi, row in enumerate(rows):
                cursor = 0
                base = vi * stride
                for pack_char, ncomp, off in packers:
                    comps = row[cursor:cursor + ncomp]
                    cursor += ncomp
                    packed = struct.pack(f"{ncomp}{pack_char}", *comps)
                    buf[base + off:base + off + len(packed)] = packed
            vbo_path.write_bytes(bytes(buf))
            vcount = len(rows)
        else:
            print(f"[{RED}FAIL{NC}] {test_name} (vertices: need data/bytes_path)")
            return False
        vbo_spec = (vbo_path, vcount, stride, attrib_tuples)

    depth_enabled = bool(spec.get("depth"))
    depth_check = depth_enabled and bool(spec.get("check_depth", depth_enabled))

    outputs: dict[str, bytes] = {}
    depth_outputs: dict[str, bytes] = {}
    dispatch_errors: list[str] = []
    for backend, (vs, fs) in backends.items():
        out_bin = test_out / f"{test_name}_{backend}.bin"
        depth_bin = (test_out / f"{test_name}_{backend}_depth.bin"
                     if depth_check else None)
        ok, msg = dispatch_raster(runner, vs, fs, out_bin, spec,
                                  resource_bins=resource_bins,
                                  texture_bins=texture_bins,
                                  sampler_base=hlsl_sampler_base if backend == "hlsl" else 0,
                                  depth_output_bin=depth_bin,
                                  vbo_spec=vbo_spec)
        if not ok:
            dispatch_errors.append(f"{backend}: {msg}")
            continue
        outputs[backend] = out_bin.read_bytes()
        if depth_check and depth_bin is not None and depth_bin.exists():
            depth_outputs[backend] = depth_bin.read_bytes()

    if "spirv" not in outputs:
        print(f"[{RED}FAIL{NC}] {test_name} (native raster dispatch failed)")
        for e in dispatch_errors:
            print(f"       {e}")
        return False

    reference = outputs["spirv"]
    test_failed = False
    details: list[str] = []
    for backend, data in outputs.items():
        if backend == "spirv":
            continue
        ok, msg = compare_bytes(reference, data, spec)
        if not ok:
            test_failed = True
            details.append(f"{backend}: {msg}")
    try:
        colors, depth = raster_reference(spec)
    except (ValueError, KeyError, IndexError) as error:
        print(f"[{RED}FAIL{NC}] {test_name} (raster reference: {error})")
        return False
    if colors:
        for backend, data in outputs.items():
            ok, msg = compare_raster_colors(colors, data, spec)
            if not ok:
                test_failed = True
                details.append(f"{backend} expected: {msg}")
    # Depth readback is always float32; compare with the same tolerance as
    # the color output (or 0 by default). We synthesize a depth-only spec so
    # compare_bytes picks the float path.
    if depth_check:
        depth_ref = depth_outputs.get("spirv")
        depth_expected = values_to_bytes("float", depth) if depth is not None else None
        depth_spec = {
            "tolerance": float(spec.get("depth_tolerance", spec.get("tolerance", 0.0))),
            "output_type": "float",
        }
        for backend in outputs:
            if backend not in depth_outputs:
                test_failed = True
                details.append(f"{backend}: missing depth readback")
                continue
            data = depth_outputs[backend]
            if backend != "spirv" and depth_ref is not None:
                ok, msg = compare_bytes(depth_ref, data, depth_spec)
                if not ok:
                    test_failed = True
                    details.append(f"{backend} depth: {msg}")
            if depth_expected is not None:
                ok, msg = compare_bytes(depth_expected, data, depth_spec)
                if not ok:
                    test_failed = True
                    details.append(f"{backend} depth expected: {msg}")
    for e in dispatch_errors:
        test_failed = True
        details.append(e)

    if test_failed:
        print(f"[{RED}FAIL{NC}] {test_name}")
        for d in details:
            print(f"       {d}")
        return False

    backend_names = ", ".join(sorted(outputs.keys()))
    extra = []
    if int(spec.get("mrt", 1)) > 1:
        extra.append(f"mrt={spec['mrt']}")
    if depth_enabled:
        extra.append("depth")
    if vbo_spec is not None:
        extra.append("vbo")
    oracle = "CPU oracle" if colors else "differential only"
    tag = ", ".join(["raster", oracle, *extra])
    print(f"[{GREEN}PASS{NC}] {test_name} ({backend_names}, {tag})")
    return True


def run_equivalence_suite(root: Path, bwslc: Path, runner: Path,
                          modules_dir: Path, verbose: bool,
                          spirv_val: bool = False) -> tuple[int, int]:
    equiv_dir = root / "tests" / "equivalence"
    if not equiv_dir.exists():
        return 0, 0

    output_root = equiv_dir / "output"
    shutil.rmtree(output_root, ignore_errors=True)
    output_root.mkdir(parents=True, exist_ok=True)

    passed = 0
    failed = 0

    print()
    print("========================================")
    print("Equivalence Test Suite")
    print("========================================")

    for spec_file in sorted(equiv_dir.glob("*.json")):
        test_name = spec_file.stem
        shader_file = equiv_dir / f"{test_name}.bwsl"
        if not shader_file.exists():
            print(f"[{YELLOW}SKIP{NC}] {test_name} (missing shader)")
            continue

        with spec_file.open("r", encoding="utf-8") as f:
            spec = json.load(f)

        test_out = output_root / test_name
        test_out.mkdir(exist_ok=True)

        compile_result = run_command(
            [
                str(bwslc),
                str(shader_file),
                "-o", str(test_out),
                "-modules", str(modules_dir),
                "-all",
                # Per test ("bwslc_args" in its .json); --optimizations wins.
                *spec.get("bwslc_args", []),
                *(["--optimizations", EQUIVALENCE_OPTIMIZATIONS] if EQUIVALENCE_OPTIMIZATIONS else []),
            ],
            cwd=root,
        )
        if compile_result.returncode != 0:
            print(f"[{RED}FAIL{NC}] {test_name} (compile)")
            if verbose:
                print(compile_result.stdout)
            failed += 1
            continue

        if spec.get("mode") == "raster":
            ok = run_raster_equiv_test(test_name, test_out, spec, runner,
                                       verbose, spirv_val=spirv_val)
            if ok:
                passed += 1
            else:
                failed += 1
            continue

        # Match every backend to the dispatch order in the case. Alphabetical
        # order can silently run a consumer before the pass producing its data.
        def compute_outputs(suffix):
            paths = find_stage_outputs(test_out, test_name, "comp", suffix)
            return ordered_compute_outputs(paths, test_name, spec) if paths else []

        try:
            native_spvs = compute_outputs("spv")
            hlsl_files = compute_outputs("hlsl")
            glsl_files = compute_outputs("glsl")
            if not native_spvs:
                raise ValueError("no native .spv produced")
        except ValueError as error:
            print(f"[{RED}FAIL{NC}] {test_name} ({error})")
            failed += 1
            continue

        if spirv_val:
            spv_val_failed = False
            for spv in native_spvs:
                ok_v, msg_v = validate_spirv(spv)
                if not ok_v:
                    print(f"[{RED}FAIL{NC}] {test_name} (native spirv-val)")
                    print(f"       {spv.name}: {msg_v}")
                    spv_val_failed = True
                    break
            if spv_val_failed:
                failed += 1
                continue

        # Backend -> list of per-pass .spv paths.
        backends_spv: dict[str, list[Path]] = {"spirv": list(native_spvs)}

        # HLSL / GLSL cross-compile: one per pass, converted individually.
        if hlsl_files:
            converted = []
            all_ok = True
            for idx, f in enumerate(hlsl_files):
                spv = test_out / f"{test_name}_pass{idx}_hlsl.spv"
                ok, msg = convert_hlsl_to_spirv(f, spv)
                if not ok:
                    if verbose:
                        print(f"       {YELLOW}HLSL -> SPIR-V skipped{NC}: {msg}")
                    all_ok = False
                    break
                converted.append(spv)
            if all_ok and spirv_val:
                for spv in converted:
                    ok_v, msg_v = validate_spirv(spv)
                    if not ok_v:
                        print(f"[{RED}FAIL{NC}] {test_name} (hlsl-rt spirv-val)")
                        print(f"       {spv.name}: {msg_v}")
                        all_ok = False
                        break
            if all_ok:
                backends_spv["hlsl"] = converted

        if glsl_files:
            converted = []
            all_ok = True
            for idx, f in enumerate(glsl_files):
                spv = test_out / f"{test_name}_pass{idx}_glsl.spv"
                ok, msg = convert_glsl_to_spirv(f, spv)
                if not ok:
                    if verbose:
                        print(f"       {YELLOW}GLSL -> SPIR-V skipped{NC}: {msg}")
                    all_ok = False
                    break
                converted.append(spv)
            if all_ok and spirv_val:
                for spv in converted:
                    ok_v, msg_v = validate_spirv(spv)
                    if not ok_v:
                        print(f"[{RED}FAIL{NC}] {test_name} (glsl-rt spirv-val)")
                        print(f"       {spv.name}: {msg_v}")
                        all_ok = False
                        break
            if all_ok:
                backends_spv["glsl"] = converted

        missing_backends = missing_equivalence_backends(spec, backends_spv)
        for backend, reason in spec.get("backend_notes", {}).items():
            if backend not in backends_spv:
                print(f"       {test_name}: {backend} not exercised: {reason}")
        if missing_backends:
            print(f"[{RED}FAIL{NC}] {test_name} "
                  f"(missing required backend(s): {', '.join(missing_backends)})")
            failed += 1
            continue

        input_bin: Path | None = None
        if "input_values" in spec:
            input_bin = test_out / f"{test_name}_input.bin"
            pack_input_values(spec, input_bin)
        elif "input_bytes" in spec:
            input_bin = Path(spec["input_bytes"])

        outputs: dict[str, bytes] = {}
        dispatch_errors: list[str] = []
        for backend, spv_files in backends_spv.items():
            out_bin = test_out / f"{test_name}_{backend}.bin"
            ok, msg = dispatch_equiv(runner, spv_files, out_bin, spec, input_bin)
            if not ok:
                dispatch_errors.append(f"{backend}: {msg}")
                continue
            outputs[backend] = out_bin.read_bytes()

        if "spirv" not in outputs:
            print(f"[{RED}FAIL{NC}] {test_name} (native dispatch failed)")
            for e in dispatch_errors:
                print(f"       {e}")
            failed += 1
            continue

        reference = outputs["spirv"]
        test_failed = False
        details: list[str] = []
        for backend, data in outputs.items():
            if backend == "spirv":
                continue
            ok, msg = compare_bytes(reference, data, spec)
            if not ok:
                test_failed = True
                details.append(f"{backend}: {msg}")
        if "expected_values" in spec:
            expected = values_to_bytes(spec.get("output_type", "float"),
                                       spec["expected_values"])
            for backend, data in outputs.items():
                ok, msg = compare_bytes(expected, data, spec)
                if not ok:
                    test_failed = True
                    details.append(f"{backend} expected: {msg}")

        for e in dispatch_errors:
            test_failed = True
            details.append(e)

        if test_failed:
            print(f"[{RED}FAIL{NC}] {test_name}")
            for d in details:
                print(f"       {d}")
            failed += 1
        else:
            backend_names = ", ".join(sorted(outputs.keys()))
            oracle = "CPU oracle" if "expected_values" in spec else "differential only"
            print(f"[{GREEN}PASS{NC}] {test_name} ({backend_names}, {oracle})")
            passed += 1

    print("----------------------------------------")
    print(f"Equivalence: {passed} passed, {failed} failed")

    return passed, failed


def run_optimization_flag_tests(bwslc: Path, root: Path, script_dir: Path,
                                output_dir: Path, modules_dir: Path) -> tuple[int, int]:
    """--optimizations: bad lists are CLI errors, and groups and names change
    what's generated."""
    passed = failed = 0
    shader = script_dir / "equivalence" / "test_common_subexpressions.bwsl"
    out_root = output_dir / "optimization_flags"

    def run(args: list[str], standalone: bool = False) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [str(bwslc), *args, *([] if standalone else ["-modules", str(modules_dir)])],
            cwd=root,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=60,
        )

    def report(name: str, ok: bool, message: str = "") -> None:
        nonlocal passed, failed
        if ok:
            print(f"[{GREEN}PASS{NC}] optimizations/{name}")
            passed += 1
        else:
            print(f"[{RED}FAIL{NC}] optimizations/{name}")
            if message:
                print(f"       Error: {message}")
            failed += 1

    errors = {
        "unknown_name": ("nope", "unknown optimization or group 'nope'"),
        "two_groups": ("amd,nvidia", "more than one optimization group"),
        # Only no- disables: a leading - reads like another option.
        "dash_prefix": ("amd,-dead-values", "unknown optimization or group '-dead-values'"),
        "enabled_and_disabled": ("common-subexpressions,no-common-subexpressions",
                                 "'common-subexpressions' is both enabled and disabled"),
    }
    for name, (value, expected) in errors.items():
        result = run([str(shader), "-check", "--optimizations", value])
        output = result.stdout + result.stderr
        report(name, result.returncode != 0 and "BWSL0104" in output and expected in output,
               f"exit={result.returncode} output={output[-300:]!r}")

    def spirv(value: str | None, folder: str | None = None) -> bytes | None:
        out = out_root / (folder or value or "none").replace(",", "_")
        args = [str(shader), "-spv", "-o", str(out)]
        if value is not None:
            args += [f"--optimizations={value}"]
        if run(args).returncode != 0:
            return None
        files = sorted(out.glob("*.spv"))
        return b"".join(f.read_bytes() for f in files) if files else None

    unset, default, off = spirv(None), spirv("default"), spirv("off")
    report("default_when_unset", unset is not None and unset == default)
    report("off_changes_output", off is not None and off != default)
    # A name overrides the group, wherever it is in the list.
    report("name_overrides_group", spirv("common-subexpressions,off") not in (None, off))
    report("no_prefix_disables", spirv("no-common-subexpressions") not in (None, default))

    flag = "--list-optimizations"
    catalog = run([flag], standalone=True)
    again = run([flag], standalone=True)
    report("list_stable", catalog.returncode == again.returncode == 0 and
           not catalog.stderr and catalog.stdout == again.stdout, catalog.stderr[-300:])
    try:
        data = json.loads(catalog.stdout)
        opts, groups = data["optimizations"], data["groups"]
        keys = [opt["key"] for opt in opts]
        names = [group["name"] for group in groups]
        membership = {g["name"]: g["optimizations"] for g in groups}
        help_text = run(["--help"]).stdout
        report("list_keys", len(keys) == len(set(keys)) and
               {"dead-values", "phi-variables", "loop-unrolling"}.issubset(keys) and
               ", ".join(keys) in help_text)
        report("list_groups", len(names) == len(set(names)) and
               {"off", "default", "amd", "intel", "nvidia"}.issubset(names) and
               not membership["off"] and "constant-propagation" in membership["default"] and
               ", ".join(names) in help_text)
        report("list_descriptions", all(
            opt["description"].strip() and "<" not in opt["description"] and
            re.search(r"<code>.+?</code>", opt["longDescription"])
            for opt in opts))
        report("list_membership", all(
            opt["groups"] == [name for name in names if opt["key"] in membership[name]]
            for opt in opts) and all(
            group["optimizations"] == [opt["key"] for opt in opts if group["name"] in opt["groups"]]
            for group in groups))
        for name, members in membership.items():
            # The group and the explicit list starting from off must compile
            # to the same module. Use a short directory name for long lists.
            configured = spirv(name)
            explicit = spirv(",".join(["off", *members]), "listed_" + name)
            report("list_matches_" + name, configured is not None and configured == explicit)
        enabled = run([str(shader), "-check", "--optimizations", ",".join(["off", *keys])])
        report("listed_names_parse", enabled.returncode == 0, enabled.stderr[-300:])
    except (ValueError, KeyError, TypeError, AttributeError) as error:
        report("list_schema", False, str(error))

    for name, args in (
        ("file_first", [str(shader), flag]),
        ("file_last", [flag, str(shader)]),
        ("repeated", [flag, flag]),
        ("help_first", ["--help", flag]),
        ("help_last", [flag, "--help"]),
        ("option_value", ["-modules", flag]),
        ("json_errors", [flag, "--errors-json"]),
    ):
        result = run(args, standalone=True)
        text = result.stdout + result.stderr
        report("list_rejects_" + name, result.returncode != 0 and "BWSL0105" in text and
               "must be used alone" in text and '"optimizations": [' not in text, text[-300:])
    return passed, failed


def run_batch_mode_tests(bwslc: Path, root: Path, script_dir: Path,
                         output_dir: Path, modules_dir: Path) -> tuple[int, int]:
    """Smoke tests for bwslc batch mode: multiple inputs, directory scanning,
    manifests, and the aggregated -errors-json document."""
    passed = failed = 0

    good_a = script_dir / "unsorted" / "arrays_basic.bwsl"
    good_b = script_dir / "unsorted" / "array_indexing.bwsl"
    bad = script_dir / "error_cases" / "missing_variable.bwsl"

    def run(args: list[str]) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [str(bwslc), *args, "-modules", str(modules_dir)],
            cwd=root,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=60,
        )

    def report(name: str, ok: bool, message: str = "") -> None:
        nonlocal passed, failed
        if ok:
            print(f"[{GREEN}PASS{NC}] batch/{name}")
            passed += 1
        else:
            print(f"[{RED}FAIL{NC}] batch/{name}")
            if message:
                print(f"       Error: {message}")
            failed += 1

    # 1. File-list batch: every unit compiles, the bad one fails, exit code 1,
    #    and the summary reports the aggregate instead of bailing early.
    result = run([str(good_a), str(good_b), str(bad), "-check"])
    summary_ok = (
        result.returncode == 1
        and "==== Batch summary ====" in result.stdout
        and "succeeded: 2, failed: 1" in result.stdout
        and str(bad) in result.stdout
    )
    report("file_list_compile_everything", summary_ok,
           f"exit={result.returncode} stdout={result.stdout[-400:]!r}")

    # 2. Aggregated -errors-json document for the whole batch.
    result = run([str(good_a), str(bad), "-check", "-errors-json"])
    try:
        doc = json.loads(result.stdout)
        json_ok = (
            doc.get("batch") is True
            and doc.get("success") is False
            and doc.get("fileCount") == 2
            and doc.get("failedCount") == 1
            and len(doc.get("files", [])) == 2
            and doc["files"][0].get("success") is True
            and doc["files"][1].get("success") is False
            and doc["files"][1].get("errorCount", 0) >= 1
        )
        report("errors_json_aggregate", json_ok, f"document={doc!r}"[:400])
    except json.JSONDecodeError as exc:
        report("errors_json_aggregate", False,
               f"invalid JSON: {exc}: {result.stdout[:400]!r}")

    # 3. Single-file -errors-json keeps the original (non-batch) shape.
    result = run([str(bad), "-check", "-errors-json"])
    try:
        doc = json.loads(result.stdout)
        report("errors_json_single_file_shape",
               "batch" not in doc and doc.get("tool") == "bwslc"
               and doc.get("success") is False,
               f"document keys={sorted(doc.keys())!r}")
    except json.JSONDecodeError as exc:
        report("errors_json_single_file_shape", False, f"invalid JSON: {exc}")

    # 4. Directory input: recursive scan with output mirroring the subtree.
    batch_dir = output_dir / "batch_dir_input"
    sub_dir = batch_dir / "sub"
    sub_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy(good_a, batch_dir / good_a.name)
    shutil.copy(good_b, sub_dir / good_b.name)
    batch_out = output_dir / "batch_dir_output"
    result = run([str(batch_dir), "-o", str(batch_out), "-no-validate"])
    spv_root = list(batch_out.glob("*.vert.spv"))
    spv_sub = list((batch_out / "sub").glob("*.vert.spv"))
    report("directory_recursive_scan",
           result.returncode == 0 and "Files: 2, succeeded: 2" in result.stdout
           and len(spv_root) >= 1 and len(spv_sub) >= 1,
           f"exit={result.returncode} root={spv_root} sub={spv_sub}")

    # 5. Manifest input: entries relative to the manifest, '#' comments,
    #    directories allowed, duplicates collapsed.
    manifest = output_dir / "batch_manifest.txt"
    manifest.write_text(
        "# batch manifest\n"
        f"{good_a}\n"
        "batch_dir_input/sub\n"
        f"{good_a}\n",
        encoding="utf-8",
    )
    result = run(["-manifest", str(manifest), "-check"])
    report("manifest_input",
           result.returncode == 0 and "Files: 2, succeeded: 2" in result.stdout,
           f"exit={result.returncode} stdout={result.stdout[-300:]!r}")

    return passed, failed


WATCH_MODULE_SOURCE = """\
module Util {
    const float SCALE = 2.0;
    scaleVal :: (float v) -> float {
        return v * SCALE;
    }
}
"""

WATCH_SHADER_WITH_IMPORT = """\
pipeline WatchA {
    import Util

    attributes {
        position: float3
    }

    pass "Main" {
        use attributes { position }

        vertex {
            float s = Util::scaleVal(1.5);
            output.position = float4(attributes.position * s, 1.0);
        }

        fragment {
            output.color = float4(1.0, 0.0, 0.0, 1.0);
        }
    }
}
"""

WATCH_SHADER_PLAIN = """\
pipeline {name} {{
    attributes {{
        position: float3
    }}

    pass "Main" {{
        use attributes {{ position }}

        vertex {{
            output.position = float4(attributes.position, 1.0);
        }}

        fragment {{
            output.color = float4(0.0, 1.0, 0.0, 1.0);
        }}
    }}
}}
"""


def run_watch_mode_tests(bwslc: Path, root: Path,
                         output_dir: Path) -> tuple[int, int]:
    """Smoke tests for bwslc watch mode: the resident process must emit one
    -errors-json build document per rebuild, recompile only changed units,
    track module dependencies, and pick up files added to watched
    directories."""
    import signal as signal_module
    import threading
    import time

    passed = failed = 0

    def norm(p) -> str:
        # bwslc may report forward- or backslash-separated paths depending
        # on host platform and how the watched directory was passed in;
        # normalize both sides before substring-matching against them.
        return str(p).replace("\\", "/")

    def report(name: str, ok: bool, message: str = "") -> None:
        nonlocal passed, failed
        if ok:
            print(f"[{GREEN}PASS{NC}] watch/{name}")
            passed += 1
        else:
            print(f"[{RED}FAIL{NC}] watch/{name}")
            if message:
                print(f"       Error: {message}")
            failed += 1

    # Guard rail: -watch cannot be combined with --stdin.
    result = subprocess.run(
        [str(bwslc), "-watch", "--stdin"],
        cwd=root, input="", stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        text=True, encoding="utf-8", errors="replace", timeout=60)
    report("stdin_rejected",
           result.returncode == 1 and "-watch" in result.stderr,
           f"exit={result.returncode} stderr={result.stderr[:200]!r}")

    # Self-contained fixture: two units, one importing a module from mods/.
    watch_root = output_dir / "watch_mode"
    shutil.rmtree(watch_root, ignore_errors=True)
    shaders_dir = watch_root / "shaders"
    mods_dir = watch_root / "mods"
    out_dir = watch_root / "out"
    shaders_dir.mkdir(parents=True)
    mods_dir.mkdir()
    out_dir.mkdir()
    (mods_dir / "util.bwsl").write_text(WATCH_MODULE_SOURCE, encoding="utf-8")
    shader_a = shaders_dir / "a.bwsl"
    shader_b = shaders_dir / "b.bwsl"
    shader_a.write_text(WATCH_SHADER_WITH_IMPORT, encoding="utf-8")
    shader_b.write_text(WATCH_SHADER_PLAIN.format(name="WatchB"), encoding="utf-8")

    proc = subprocess.Popen(
        [str(bwslc), str(shaders_dir), "-modules", str(mods_dir),
         "-o", str(out_dir), "-no-validate", "-errors-json",
         "-watch", "-watch-interval", "100"],
        cwd=root, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
        text=True, encoding="utf-8", errors="replace")

    # Each build event is one pretty-printed JSON document whose closing
    # brace sits at column zero — that is the documented stream framing.
    docs: list[dict] = []
    docs_lock = threading.Lock()

    def read_documents() -> None:
        pending: list[str] = []
        assert proc.stdout is not None
        for line in proc.stdout:
            pending.append(line)
            if line.rstrip("\n") == "}":
                try:
                    doc = json.loads("".join(pending))
                except json.JSONDecodeError:
                    doc = {"invalid": "".join(pending)}
                pending = []
                with docs_lock:
                    docs.append(doc)

    reader = threading.Thread(target=read_documents, daemon=True)
    reader.start()

    def wait_for_docs(count: int, deadline_s: float = 30.0) -> list[dict]:
        deadline = time.monotonic() + deadline_s
        while time.monotonic() < deadline:
            with docs_lock:
                if len(docs) >= count:
                    return list(docs)
            time.sleep(0.05)
        with docs_lock:
            return list(docs)

    try:
        # 1. Initial build covers every unit and resolves the module import.
        seen = wait_for_docs(1)
        doc = seen[0] if seen else {}
        report("initial_build_event",
               doc.get("event") == "build" and doc.get("buildId") == 1
               and doc.get("watch") is True and doc.get("success") is True
               and doc.get("fileCount") == 2,
               f"document={doc!r}"[:500])

        # 2. Breaking one unit rebuilds only that unit and reports failure.
        shader_b.write_text(
            WATCH_SHADER_PLAIN.format(name="WatchB") + "\nbroken {\n",
            encoding="utf-8")
        seen = wait_for_docs(2)
        doc = seen[1] if len(seen) > 1 else {}
        report("rebuild_only_changed_unit",
               doc.get("buildId") == 2 and doc.get("success") is False
               and doc.get("fileCount") == 1
               and any(norm(shader_b) in norm(t) for t in doc.get("trigger", []))
               and doc.get("errorCount", 0) >= 1,
               f"document={doc!r}"[:500])

        # 3. Fixing it rebuilds and succeeds again.
        shader_b.write_text(WATCH_SHADER_PLAIN.format(name="WatchB"),
                            encoding="utf-8")
        seen = wait_for_docs(3)
        doc = seen[2] if len(seen) > 2 else {}
        report("rebuild_after_fix",
               doc.get("buildId") == 3 and doc.get("success") is True
               and doc.get("fileCount") == 1,
               f"document={doc!r}"[:500])

        # 4. Editing the module recompiles its dependent (a.bwsl), not b.
        (mods_dir / "util.bwsl").write_text(
            WATCH_MODULE_SOURCE.replace("2.0", "3.0"), encoding="utf-8")
        seen = wait_for_docs(4)
        doc = seen[3] if len(seen) > 3 else {}
        dep_files = [f.get("file", "") for f in doc.get("files", [])]
        report("module_edit_rebuilds_dependent",
               doc.get("fileCount") == 1 and doc.get("success") is True
               and any(norm(shader_a) in norm(f) for f in dep_files),
               f"document={doc!r}"[:500])

        # 5. A new file in the watched directory becomes a job live.
        shader_c = shaders_dir / "c.bwsl"
        shader_c.write_text(WATCH_SHADER_PLAIN.format(name="WatchC"),
                            encoding="utf-8")
        seen = wait_for_docs(5)
        doc = seen[4] if len(seen) > 4 else {}
        report("added_file_compiles",
               doc.get("success") is True
               and any(norm(shader_c) in norm(t) for t in doc.get("trigger", []))
               and (out_dir / "c.vert.spv").exists(),
               f"document={doc!r}"[:500])
    finally:
        if os.name == "nt":
            proc.terminate()
        else:
            proc.send_signal(signal_module.SIGINT)
        try:
            exit_code = proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
            exit_code = proc.wait()

    if os.name != "nt":
        report("graceful_shutdown", exit_code == 0, f"exit={exit_code}")

    return passed, failed


def main() -> int:
    global DXC, HLSL_SPIRV_OPT, EQUIVALENCE_OPTIMIZATIONS
    parser = argparse.ArgumentParser(description="BWSL Regression Test Runner")
    parser.add_argument("--metal", "-m", action="store_true", help="Enable Metal shader validation (macOS only)")
    parser.add_argument("--hlsl", action="store_true", help="Enable HLSL validation via dxc")
    parser.add_argument("--dxc", default=os.environ.get("BWSL_DXC"),
                        help="DXC executable path (or set BWSL_DXC); used for validation and equivalence")
    parser.add_argument("--hlsl-spirv-opt", default=os.environ.get("BWSL_HLSL_SPIRV_OPT"),
                        help="Use DXC -O0 followed by this standalone spirv-opt -O for HLSL round trips; "
                             "DXIL validation is unchanged (or set BWSL_HLSL_SPIRV_OPT)")
    parser.add_argument("--glsl", action="store_true", help="Enable GLSL validation via glslangValidator")
    parser.add_argument("--gles", action="store_true", help="Enable GLES validation via glslangValidator")
    parser.add_argument("--all-validators", "-A", action="store_true", help="Enable Metal/HLSL/GLSL/GLES validators")
    parser.add_argument("--equivalence", "-E", action="store_true", help="Run cross-backend equivalence compute tests via Vulkan")
    parser.add_argument("--spirv-val", action="store_true",
                        help="Run spirv-val on every produced SPIR-V module (auto-on if spirv-val is installed)")
    parser.add_argument("--no-spirv-val", action="store_true",
                        help="Disable spirv-val even if the tool is installed")
    parser.add_argument("--compiler",
                        help="Path to an alternate bwslc binary (e.g. bwslc-sanitize). "
                             "If omitted, the default build/bwslc is used.")
    parser.add_argument(
        "--update-golden",
        "-u",
        action="store_true",
        help="Update golden files with current backend output",
    )
    parser.add_argument("--verbose", "-v", action="store_true", help="Show detailed output")
    parser.add_argument("--optimizations",
                        help="Compile the equivalence suite with bwslc --optimizations LIST "
                             "(e.g. off), so each optimization's absence is checked on the GPU")
    args = parser.parse_args()
    EQUIVALENCE_OPTIMIZATIONS = args.optimizations

    if args.dxc:
        resolved_dxc = shutil.which(args.dxc)
        if resolved_dxc is None:
            parser.error(f"DXC executable not found or not executable: {args.dxc}")
        DXC = resolved_dxc
    if args.hlsl_spirv_opt:
        optimizer = shutil.which(args.hlsl_spirv_opt)
        if optimizer is None:
            parser.error(f"SPIR-V optimizer not found or not executable: {args.hlsl_spirv_opt}")
        HLSL_SPIRV_OPT = str(Path(optimizer).resolve())
        print(f"HLSL round-trip optimization: DXC -O0, then {HLSL_SPIRV_OPT} -O")
        print(run_command([HLSL_SPIRV_OPT, "--version"]).stdout.strip())
    if (args.hlsl or args.all_validators or args.equivalence) and has_hlsl_tooling():
        DXC = str(Path(shutil.which(DXC)).resolve())
        version = run_command([DXC, "--version"])
        print(f"DXC: {DXC}")
        print(version.stdout.strip())

    metal_validation = args.metal or args.all_validators or args.update_golden
    hlsl_validation = args.hlsl or args.all_validators
    glsl_validation = args.glsl or args.all_validators
    gles_validation = args.gles or args.all_validators
    update_golden = args.update_golden
    verbose = args.verbose
    if args.no_spirv_val:
        spirv_val = False
    elif args.spirv_val:
        spirv_val = True
    else:
        spirv_val = has_spirv_val_tooling()

    script_dir = Path(__file__).resolve().parent
    root = script_dir.parent
    unsorted_dir = script_dir / "unsorted"
    engine_dir = script_dir / "from_engine"
    output_dir = script_dir / "output"
    golden_dir = script_dir / "golden"
    modules_dir = root / "modules"
    metal_module_cache_dir = output_dir / ".metal-module-cache"

    if metal_validation and not has_metal_tooling():
        print(f"{YELLOW}Warning: Metal validation requested but not available (requires macOS with Xcode){NC}")
        metal_validation = False

    if hlsl_validation and not has_hlsl_tooling():
        print(f"{YELLOW}Warning: HLSL validation requested but `dxc` not found on PATH{NC}")
        hlsl_validation = False

    if (glsl_validation or gles_validation) and not has_glsl_tooling():
        print(f"{YELLOW}Warning: GLSL/GLES validation requested but `glslangValidator` not found on PATH{NC}")
        glsl_validation = False
        gles_validation = False

    shutil.rmtree(output_dir, ignore_errors=True)
    output_dir.mkdir(parents=True, exist_ok=True)
    golden_dir.mkdir(parents=True, exist_ok=True)

    if args.compiler:
        bwslc = Path(args.compiler).resolve()
        if not bwslc.exists():
            print(f"{RED}--compiler path does not exist: {bwslc}{NC}")
            return 1
        print(f"Compiler: {BLUE}{bwslc}{NC} (overridden)")
    else:
        bwslc = compiler_path(root)
        if not bwslc.exists():
            print(f"{YELLOW}Building compiler...{NC}")
            if not build_compiler(root):
                print(f"{RED}Failed to build compiler{NC}")
                return 1
            bwslc = compiler_path(root)
            if not bwslc.exists():
                print(f"{RED}Failed to build compiler{NC}")
                return 1

    passed = failed = skipped = 0
    metal_passed = metal_failed = 0
    hlsl_passed = hlsl_failed = 0
    glsl_passed = glsl_failed = 0
    gles_passed = gles_failed = 0
    golden_passed = golden_failed = golden_updated = 0

    print("========================================")
    print("BWSL Regression Test Suite")
    print("========================================")
    if metal_validation:
        print(f"Metal validation: {GREEN}enabled{NC}")
    if hlsl_validation:
        print(f"HLSL validation:  {GREEN}enabled{NC}")
    if glsl_validation:
        print(f"GLSL validation:  {GREEN}enabled{NC}")
    if gles_validation:
        print(f"GLES validation:  {GREEN}enabled{NC}")
    if spirv_val:
        print(f"SPIR-V validation: {GREEN}enabled{NC} (spirv-val)")
    if update_golden:
        print(f"Mode: {BLUE}updating golden files{NC}")
    print()

    global KNOWN_TEST_STEMS
    KNOWN_TEST_STEMS = {
        path.stem
        for directory in (unsorted_dir, engine_dir, script_dir / "equivalence")
        if directory.exists()
        for path in directory.glob("*.bwsl")
    }

    shader_tests: list[dict] = []
    compile_groups: dict[tuple[Path, tuple[str, ...]], list[Path]] = {}
    multi_backend_validation = hlsl_validation or glsl_validation or gles_validation

    # Keep both Particles fixtures independent even if one of them changes.
    engine_files = [engine_dir / f"{name}.bwsl" for name in ENGINE_PASSES]
    for test_file in sorted(unsorted_dir.glob("*.bwsl")) + engine_files:
        test_name = test_file.stem
        is_engine = test_file.parent == engine_dir
        destination = output_dir / "from_engine" if is_engine else output_dir

        if is_module_file(test_file):
            print(f"[{YELLOW}SKIP{NC}] {test_name} (module file)")
            skipped += 1
            continue

        translation_expectations = None if is_engine else TRANSLATION_EXPECTATION_TESTS.get(test_name)
        text_goldens = [] if is_engine else find_text_golden_files(golden_dir, test_name)
        compile_args: list[str] = []
        needs_internals = (
            test_name in INLINE_RETURN_TESTS or
            translation_expectations is not None or
            test_name == "wave_operations"
        )
        needs_all_outputs = (
            bool(text_goldens)
            or translation_expectations is not None
            or multi_backend_validation
        )

        if needs_all_outputs:
            compile_args.append("-all")
        elif metal_validation:
            compile_args.append("-metal")
        if is_engine:
            compile_args.extend(["-spv", "-validation", "strict"])

        if needs_internals:
            compile_args.append("-internals")
        compile_args.extend(TRANSLATION_EXTRA_ARGS.get(test_name, ()))

        shader_tests.append({
            "file": test_file,
            "name": test_name,
            "destination": destination,
            "translation_expectations": translation_expectations,
            "text_goldens": text_goldens,
        })
        compile_groups.setdefault((destination, tuple(compile_args)), []).append(test_file)

    compile_results: dict[Path, CompilerFileResult] = {}
    if compile_groups:
        print(f"Compiling {len(shader_tests)} shader test(s) in {len(compile_groups)} batch group(s)...")
        for (destination, compile_args), files in compile_groups.items():
            compile_results.update(
                run_compiler_batch(
                    bwslc,
                    root,
                    files,
                    destination,
                    modules_dir,
                    compile_args,
                )
            )
        print()

    for test in shader_tests:
        test_file = test["file"]
        test_name = test["name"]
        destination = test["destination"]
        is_engine = test_file.parent == engine_dir
        label = f"from_engine/{test_name}" if is_engine else test_name
        translation_expectations = test["translation_expectations"]
        text_goldens = test["text_goldens"]
        result = compile_results.get(
            path_key(test_file),
            failed_result("missing compiler batch result"),
        )

        expected_error = TOP_LEVEL_EXPECTED_ERROR_TESTS.get(test_name)
        if expected_error is not None:
            error_text = result.stdout.strip()
            if result.returncode == 0:
                print(f"[{RED}FAIL{NC}] {test_name}")
                print("       Error: invalid top-level error test unexpectedly succeeded")
                failed += 1
                continue
            if expected_error not in error_text:
                print(f"[{RED}FAIL{NC}] {test_name}")
                print(f"       Error: expected '{expected_error}' in error output, got: {error_text}")
                failed += 1
                continue
            print(f"[{GREEN}PASS{NC}] {test_name}")
            passed += 1
            continue

        if result.returncode != 0:
            error_text = result.stdout.strip()
            if not error_text:
                unsigned_code = result.returncode & 0xFFFFFFFF
                error_text = f"process exited with code {result.returncode} (0x{unsigned_code:08X})"
            print(f"[{RED}FAIL{NC}] {label}")
            print(f"       Error: {error_text}")
            failed += 1
            continue

        if is_engine:
            expected = engine_stages(test_name)
            actual = {f.stem for f in find_spirv_outputs(destination, test_name)}
            if actual != expected:
                print(f"[{RED}FAIL{NC}] {label} stage mismatch: {sorted(expected ^ actual)}")
                failed += 1
                continue

        if spirv_val:
            spv_val_failed = False
            for spv_file in find_spirv_outputs(destination, test_name):
                ok_sv, msg_sv = validate_spirv(spv_file)
                if not ok_sv:
                    print(f"[{RED}FAIL{NC}] {label}")
                    print(f"       spirv-val {spv_file.name}: {msg_sv}")
                    failed += 1
                    spv_val_failed = True
                    break
            if spv_val_failed:
                continue

        print(f"[{GREEN}PASS{NC}] {label}")
        passed += 1

        if test_name in INLINE_RETURN_JUMP_TESTS:
            path, lookup_message = find_stage_file(output_dir, test_name, "vert", "internals.json")
            if path is None:
                ok, message = False, lookup_message
            else:
                ok, message = check_inline_return_jump(path)
            if not ok:
                print(f"[{RED}FAIL{NC}] {test_name}")
                print("       Error: inline return jump check failed")
                if message:
                    print(f"       Detail: {message}")
                failed += 1
                passed -= 1
                continue

        if test_name in INLINE_RETURN_LOOP_TESTS:
            path, lookup_message = find_stage_file(output_dir, test_name, "vert", "internals.json")
            if path is None:
                ok, message = False, lookup_message
            else:
                ok, message = check_inline_return_loop(path)
            if not ok:
                print(f"[{RED}FAIL{NC}] {test_name}")
                print("       Error: inline return loop guard check failed")
                if message:
                    print(f"       Detail: {message}")
                failed += 1
                passed -= 1
                continue

        if translation_expectations is not None:
            ok, message = check_translation_expectations(output_dir, test_name, translation_expectations)
            if not ok:
                print(f"[{RED}FAIL{NC}] {test_name}")
                print(f"       Error: translation expectation mismatch: {message}")
                failed += 1
                passed -= 1
                continue

        if test_name == "wave_operations":
            ok, message = check_wave_operations(output_dir)
            if not ok:
                print(f"[{RED}FAIL{NC}] {test_name}")
                print(f"       Error: wave SPIR-V expectation mismatch: {message}")
                failed += 1
                passed -= 1
                continue

        if test_name in VARIANT_REFLECTION_TESTS:
            variant_expectations = VARIANT_REFLECTION_TESTS[test_name]

            ok, data, message = run_variant_dump(bwslc, root, test_file, modules_dir)
            if not ok:
                print(f"[{RED}FAIL{NC}] {test_name}")
                print(f"       Error: variant reflection dump failed: {message}")
                failed += 1
                passed -= 1
                continue

            ok, message = check_variant_reflection(
                data,
                variant_expectations["declared"],
                variant_expectations["implicit"],
                variant_expectations["default_selected"],
            )
            if not ok:
                print(f"[{RED}FAIL{NC}] {test_name}")
                print(f"       Error: variant reflection mismatch: {message}")
                failed += 1
                passed -= 1
                continue

            ok, data, message = run_variant_dump(
                bwslc,
                root,
                test_file,
                modules_dir,
                variant_expectations["override_args"],
            )
            if not ok:
                print(f"[{RED}FAIL{NC}] {test_name}")
                print(f"       Error: overridden variant reflection dump failed: {message}")
                failed += 1
                passed -= 1
                continue

            ok, message = check_variant_reflection(
                data,
                variant_expectations["declared"],
                variant_expectations["implicit"],
                variant_expectations["override_selected"],
            )
            if not ok:
                print(f"[{RED}FAIL{NC}] {test_name}")
                print(f"       Error: overridden variant reflection mismatch: {message}")
                failed += 1
                passed -= 1
                continue

            override_result = run_command(
                [
                    str(bwslc),
                    str(test_file),
                    "-o",
                    str(output_dir),
                    "-modules",
                    str(modules_dir),
                    *variant_expectations["override_args"],
                ],
                cwd=root,
            )
            if override_result.returncode != 0:
                print(f"[{RED}FAIL{NC}] {test_name}")
                print(f"       Error: legal variant override failed: {override_result.stdout.strip()}")
                failed += 1
                passed -= 1
                continue

            illegal_result = run_command(
                [
                    str(bwslc),
                    str(test_file),
                    "-modules",
                    str(modules_dir),
                    *variant_expectations["illegal_args"],
                ],
                cwd=root,
            )
            illegal_error = illegal_result.stdout.strip()
            if illegal_result.returncode == 0:
                print(f"[{RED}FAIL{NC}] {test_name}")
                print("       Error: illegal variant selection unexpectedly succeeded")
                failed += 1
                passed -= 1
                continue
            if variant_expectations["illegal_error"] not in illegal_error:
                print(f"[{RED}FAIL{NC}] {test_name}")
                print(f"       Error: illegal variant selection returned unexpected message: {illegal_error}")
                failed += 1
                passed -= 1
                continue

            specialization = variant_expectations.get("specialization")
            if specialization:
                default_output_dir = output_dir / "variant_default"
                default_result = compile_variant_outputs(
                    bwslc,
                    root,
                    test_file,
                    modules_dir,
                    default_output_dir,
                )
                if default_result.returncode != 0:
                    error_text = default_result.stdout.strip() or f"variant default compile exited with code {default_result.returncode}"
                    print(f"[{RED}FAIL{NC}] {test_name}")
                    print(f"       Error: default variant specialization compile failed: {error_text}")
                    failed += 1
                    passed -= 1
                    continue

                ok, message = check_variant_specialization(
                    default_output_dir,
                    test_name,
                    specialization["default"],
                )
                if not ok:
                    print(f"[{RED}FAIL{NC}] {test_name}")
                    print(f"       Error: default variant specialization mismatch: {message}")
                    failed += 1
                    passed -= 1
                    continue

                override_output_dir = output_dir / "variant_override"
                override_result = compile_variant_outputs(
                    bwslc,
                    root,
                    test_file,
                    modules_dir,
                    override_output_dir,
                    variant_expectations["override_args"],
                )
                if override_result.returncode != 0:
                    error_text = override_result.stdout.strip() or f"variant override compile exited with code {override_result.returncode}"
                    print(f"[{RED}FAIL{NC}] {test_name}")
                    print(f"       Error: override variant specialization compile failed: {error_text}")
                    failed += 1
                    passed -= 1
                    continue

                ok, message = check_variant_specialization(
                    override_output_dir,
                    test_name,
                    specialization["override"],
                )
                if not ok:
                    print(f"[{RED}FAIL{NC}] {test_name}")
                    print(f"       Error: override variant specialization mismatch: {message}")
                    failed += 1
                    passed -= 1
                    continue

        if metal_validation:
            for metal_file in find_metal_outputs(destination, test_name):
                metal_result = run_metal_compile(metal_file, metal_module_cache_dir)

                if metal_result.returncode != 0:
                    print(f"       {RED}Metal FAIL{NC}: {metal_file.name}")
                    if verbose:
                        for line in metal_result.stdout.splitlines()[:10]:
                            print(f"         {line}")
                    metal_failed += 1
                    continue

                metal_passed += 1

        if hlsl_validation:
            for hlsl_file in find_backend_outputs(destination, test_name, "hlsl"):
                hlsl_result = run_hlsl_compile(hlsl_file)

                if hlsl_result.returncode != 0:
                    print(f"       {RED}HLSL FAIL{NC}: {hlsl_file.name}")
                    if verbose:
                        for line in hlsl_result.stdout.splitlines()[:10]:
                            print(f"         {line}")
                    hlsl_failed += 1
                    continue

                hlsl_passed += 1

        if glsl_validation:
            for glsl_file in find_backend_outputs(destination, test_name, "glsl"):
                glsl_result = run_glslang_compile(glsl_file)

                if glsl_result.returncode != 0:
                    print(f"       {RED}GLSL FAIL{NC}: {glsl_file.name}")
                    if verbose:
                        for line in glsl_result.stdout.splitlines()[:10]:
                            print(f"         {line}")
                    glsl_failed += 1
                    continue

                glsl_passed += 1

        if gles_validation:
            for gles_file in find_backend_outputs(destination, test_name, "gles"):
                gles_result = run_glslang_compile(gles_file)

                if gles_result.returncode != 0:
                    print(f"       {RED}GLES FAIL{NC}: {gles_file.name}")
                    if verbose:
                        for line in gles_result.stdout.splitlines()[:10]:
                            print(f"         {line}")
                    gles_failed += 1
                    continue

                gles_passed += 1

        if update_golden and text_goldens:
            base_names = {path.stem for path in text_goldens}
            for base in sorted(base_names):
                for ext in ("metal", "hlsl", "glsl", "gles"):
                    generated_file = output_dir / f"{base}.{ext}"
                    golden_file = golden_dir / f"{base}.{ext}"
                    if generated_file.exists() and not golden_file.exists():
                        shutil.copyfile(generated_file, golden_file)
                        print(f"       {BLUE}Golden created{NC}: {golden_file.name}")
                        golden_updated += 1
            text_goldens = find_text_golden_files(golden_dir, test_name)

        for golden_file in text_goldens:
            generated_file = output_dir / golden_file.name
            if not generated_file.exists():
                print(f"       {RED}Golden MISS{NC}: {golden_file.name}")
                golden_failed += 1
                continue

            status, diff_text = compare_text_golden(generated_file, golden_file, update_golden, verbose)
            if status == "updated":
                print(f"       {BLUE}Golden updated{NC}: {golden_file.name}")
                golden_updated += 1
            elif status == "matched":
                if verbose:
                    print(f"       {GREEN}Golden match{NC}: {golden_file.name}")
                golden_passed += 1
            else:
                print(f"       {RED}Golden DIFF{NC}: {golden_file.name}")
                if diff_text:
                    for line in diff_text.splitlines():
                        print(f"         {line}")
                golden_failed += 1

    variant_error_dir = script_dir / "variant_errors"
    if variant_error_dir.exists():
        for test_file in sorted(variant_error_dir.glob("*.bwsl")):
            expected_error = VARIANT_ERROR_TESTS.get(test_file.name)
            if expected_error is None:
                continue

            result = run_command(
                [
                    str(bwslc),
                    str(test_file),
                    "-modules",
                    str(modules_dir),
                    "-dump-variant-space",
                ],
                cwd=root,
            )

            if result.returncode == 0:
                print(f"[{RED}FAIL{NC}] variant_errors/{test_file.stem}")
                print("       Error: invalid variant test unexpectedly succeeded")
                failed += 1
                continue

            if expected_error not in result.stdout:
                print(f"[{RED}FAIL{NC}] variant_errors/{test_file.stem}")
                print(f"       Error: expected '{expected_error}' in error output, got: {result.stdout.strip()}")
                failed += 1
                continue

            print(f"[{GREEN}PASS{NC}] variant_errors/{test_file.stem}")
            passed += 1

    error_case_dir = script_dir / "error_cases"
    if error_case_dir.exists():
        error_case_tests: list[tuple[Path, str, Path]] = []
        error_case_groups: dict[Path, list[Path]] = {}

        for test_file in sorted(error_case_dir.glob("*.bwsl")):
            expected_error = ERROR_CASE_TESTS.get(test_file.name)
            if expected_error is None:
                print(f"[{YELLOW}SKIP{NC}] error_cases/{test_file} (error expectation not defined)")
                continue

            if "SPIR-V validation" in expected_error and not has_spirv_val_tooling():
                print(f"[{YELLOW}SKIP{NC}] error_cases/{test_file.stem} (spirv-val not available)")
                skipped += 1
                continue

            module_search_dir = root / ERROR_CASE_MODULE_DIRS.get(test_file.name, Path("modules"))
            error_case_tests.append((test_file, expected_error, module_search_dir))
            error_case_groups.setdefault(module_search_dir, []).append(test_file)

        error_case_results: dict[Path, CompilerFileResult] = {}
        if error_case_groups:
            total_files = sum(len(files) for files in error_case_groups.values())
            print(f"Compiling {total_files} error-case test(s) in {len(error_case_groups)} batch group(s)...")
        for module_search_dir, files in error_case_groups.items():
            error_case_results.update(
                run_compiler_batch(
                    bwslc,
                    root,
                    files,
                    output_dir,
                    module_search_dir,
                )
            )

        for test_file, expected_error, _module_search_dir in error_case_tests:
            result = error_case_results.get(
                path_key(test_file),
                failed_result("missing compiler batch result"),
            )

            if result.returncode == 0:
                print(f"[{RED}FAIL{NC}] error_cases/{test_file.stem}")
                print("       Error: invalid error-case test unexpectedly succeeded")
                failed += 1
                continue

            if expected_error not in result.stdout:
                print(f"[{RED}FAIL{NC}] error_cases/{test_file.stem}")
                print(f"       Error: expected '{expected_error}' in error output, got: {result.stdout.strip()}")
                failed += 1
                continue

            missing_expectations = [
                expected for expected in ERROR_CASE_EXTRA_EXPECTATIONS.get(test_file.name, [])
                if not diagnostic_output_contains(result.stdout, expected)
            ]
            if missing_expectations:
                print(f"[{RED}FAIL{NC}] error_cases/{test_file.stem}")
                print(f"       Error: expected diagnostic output to include {missing_expectations}, got: {result.stdout.strip()}")
                failed += 1
                continue

            forbidden_output = [
                forbidden for forbidden in ERROR_CASE_FORBIDDEN_OUTPUT.get(test_file.name, [])
                if forbidden in result.stdout
            ]
            if forbidden_output:
                print(f"[{RED}FAIL{NC}] error_cases/{test_file.stem}")
                print(f"       Error: expected diagnostic output not to include {forbidden_output}, got: {result.stdout.strip()}")
                failed += 1
                continue

            expected_count = ERROR_CASE_EXPECTED_ERROR_COUNTS.get(test_file.name)
            actual_count = result.doc.get("errorCount") if result.doc else None
            if expected_count is not None and actual_count != expected_count:
                print(f"[{RED}FAIL{NC}] error_cases/{test_file.stem}")
                print(f"       Error: expected {expected_count} error(s), got {actual_count}: {result.stdout.strip()}")
                failed += 1
                continue

            print(f"[{GREEN}PASS{NC}] error_cases/{test_file.stem}")
            passed += 1

    ast_json_dir = script_dir / "ast_json"
    if ast_json_dir.exists():
        for test_file in sorted(ast_json_dir.glob("*.bwsl")):
            position_expectations = AST_JSON_POSITION_TESTS.get(test_file.stem)
            reference_expectations = AST_JSON_REFERENCE_TESTS.get(test_file.stem)
            if position_expectations is None and reference_expectations is None:
                print(f"[{YELLOW}SKIP{NC}] ast_json/{test_file.stem} (expectations not defined)")
                skipped += 1
                continue

            result = run_command(
                [
                    str(bwslc),
                    str(test_file),
                    "-modules",
                    str(modules_dir),
                    "-ast-json",
                ],
                cwd=root,
            )

            if result.returncode != 0:
                print(f"[{RED}FAIL{NC}] ast_json/{test_file.stem}")
                print(f"       Error: -ast-json exited with code {result.returncode}: {result.stdout.strip()}")
                failed += 1
                continue

            try:
                data = json.loads(result.stdout)
            except json.JSONDecodeError as exc:
                print(f"[{RED}FAIL{NC}] ast_json/{test_file.stem}")
                print(f"       Error: invalid AST JSON: {exc}")
                failed += 1
                continue

            if position_expectations is not None:
                ok, message = check_ast_json_positions(data, position_expectations)
                if not ok:
                    print(f"[{RED}FAIL{NC}] ast_json/{test_file.stem}")
                    print(f"       Error: AST position mismatch: {message}")
                    failed += 1
                    continue

            if reference_expectations is not None:
                ok, message = check_ast_json_references(data, reference_expectations)
                if not ok:
                    print(f"[{RED}FAIL{NC}] ast_json/{test_file.stem}")
                    print(f"       Error: AST reference mismatch: {message}")
                    failed += 1
                    continue

            print(f"[{GREEN}PASS{NC}] ast_json/{test_file.stem}")
            passed += 1

    ast_regressions = run_command(
        [sys.executable, str(script_dir / "ast_json_tests.py"), "--compiler", str(bwslc)],
        cwd=root,
    )
    if ast_regressions.returncode == 0:
        print(f"[{GREEN}PASS{NC}] ast_json/issue94_regressions")
        passed += 1
    else:
        print(f"[{RED}FAIL{NC}] ast_json/issue94_regressions")
        print(ast_regressions.stdout)
        failed += 1

    stdlib_source = (root / "src" / "core" / "bwsl_stdlib.h").read_text(encoding="utf-8")
    token_sources = "\n".join(
        (root / "src" /path).read_text(encoding="utf-8")
        for path in (
            "phases/lexing/bwsl_token_defs.h",
            "phases/lexing/bwsl_token_stream.h",
            "phases/lexing/bwsl_lexer.cpp",
        )
    )
    forbidden_hits: list[str] = []
    for name in FORBIDDEN_SOURCE_ALIAS_NAMES:
        intrinsic_pattern = rf'INTRINSIC_FIXED\([^,\n]+,\s*"{re.escape(name)}"'
        if re.search(intrinsic_pattern, stdlib_source):
            forbidden_hits.append(f"intrinsic alias '{name}'")
    if re.search(r"\bMIX\b", token_sources):
        forbidden_hits.append("mix token/keyword")

    if forbidden_hits:
        print(f"[{RED}FAIL{NC}] source_alias_surface")
        print("       Error: forbidden source spelling(s): " + ", ".join(forbidden_hits))
        failed += 1
    else:
        print(f"[{GREEN}PASS{NC}] source_alias_surface")
        passed += 1

    # Fuzzer-found regressions. Each file was a crash or hang until the
    # referenced fix landed. Pass = bwslc exits in bounded time with code 0 or
    # 1. Fail = signal death (negative code), timeout, or other non-zero exit.
    # Run them in chunks so batch mode also covers crash-regression inputs
    # without letting one hang consume the full suite indefinitely.
    fuzz_regr_dir = script_dir / "fuzz_regressions"
    if fuzz_regr_dir.exists():
        fuzz_files = sorted(fuzz_regr_dir.glob("*.bwsl"))
        fuzz_results: dict[Path, CompilerFileResult] = {}
        chunk_size = 32
        if fuzz_files:
            total_chunks = (len(fuzz_files) + chunk_size - 1) // chunk_size
            print(f"Compiling {len(fuzz_files)} fuzz-regression test(s) in {total_chunks} batch chunk(s)...")
        for start in range(0, len(fuzz_files), chunk_size):
            chunk = fuzz_files[start:start + chunk_size]
            fuzz_results.update(
                run_compiler_batch(
                    bwslc,
                    root,
                    chunk,
                    output_dir,
                    modules_dir,
                    timeout=30,
                )
            )

        for test_file in fuzz_files:
            result = fuzz_results.get(
                path_key(test_file),
                failed_result("missing compiler batch result"),
            )

            if result.returncode == -1 and "timed out" in result.stdout:
                print(f"[{RED}FAIL{NC}] fuzz_regressions/{test_file.stem}")
                print("       Error: bwslc batch chunk hung - fix likely reverted")
                failed += 1
                continue

            if result.returncode not in (0, 1):
                unsigned_code = result.returncode & 0xFFFFFFFF
                print(f"[{RED}FAIL{NC}] fuzz_regressions/{test_file.stem}")
                print(f"       Error: unexpected exit {result.returncode} (0x{unsigned_code:08X}) — regression in fuzzer-found bug")
                failed += 1
                continue

            print(f"[{GREEN}PASS{NC}] fuzz_regressions/{test_file.stem}")
            passed += 1

    batch_passed, batch_failed = run_batch_mode_tests(
        bwslc, root, script_dir, output_dir, modules_dir)
    passed += batch_passed
    failed += batch_failed

    flag_passed, flag_failed = run_optimization_flag_tests(
        bwslc, root, script_dir, output_dir, modules_dir)
    passed += flag_passed
    failed += flag_failed

    from formatter_tests import run_formatter_tests
    format_passed, format_failed = run_formatter_tests(bwslc)
    passed += format_passed
    failed += format_failed

    watch_passed, watch_failed = run_watch_mode_tests(bwslc, root, output_dir)
    passed += watch_passed
    failed += watch_failed

    from parser_module_tests import run_parser_module_tests
    module_passed, module_failed = run_parser_module_tests(bwslc)
    passed += module_passed
    failed += module_failed

    from name_validation_tests import run_name_validation_suite
    names_passed, names_failed = run_name_validation_suite(bwslc)
    passed += names_passed
    failed += names_failed

    from local_debug_names_tests import run_local_debug_names_tests
    local_names_passed, local_names_failed = run_local_debug_names_tests(bwslc)
    passed += local_names_passed
    failed += local_names_failed

    from debug_info_tests import run_debug_info_tests
    debug_info_passed, debug_info_failed = run_debug_info_tests(bwslc)
    passed += debug_info_passed
    failed += debug_info_failed

    from array_initializer_tests import run_array_initializer_tests
    array_passed, array_failed = run_array_initializer_tests(bwslc)
    passed += array_passed
    failed += array_failed

    from inline_return_tests import run_inline_return_tests
    inline_return_passed, inline_return_failed = run_inline_return_tests(bwslc)
    passed += inline_return_passed
    failed += inline_return_failed

    from derivative_divergence_tests import run_derivative_divergence_tests
    divergence_passed, divergence_failed = run_derivative_divergence_tests(bwslc)
    passed += divergence_passed
    failed += divergence_failed

    from logical_operator_tests import run_logical_operator_tests
    logical_passed, logical_failed = run_logical_operator_tests(bwslc)
    passed += logical_passed
    failed += logical_failed

    from ternary_select_tests import run_ternary_select_tests
    ternary_passed, ternary_failed = run_ternary_select_tests(bwslc)
    passed += ternary_passed
    failed += ternary_failed

    from ssa_store_tests import run_ssa_store_tests
    store_passed, store_failed = run_ssa_store_tests(
        bwslc, equiv_runner_path(root) if args.equivalence else None)
    passed += store_passed
    failed += store_failed

    from constant_propagation_tests import run_constant_propagation_tests
    constprop_passed, constprop_failed = run_constant_propagation_tests(bwslc)
    passed += constprop_passed
    failed += constprop_failed

    import hlsl_cbuffer_tests
    hlsl_cbuffer_tests.DXC = DXC
    cbuffer_passed, cbuffer_failed = hlsl_cbuffer_tests.run_hlsl_cbuffer_tests(bwslc)
    passed += cbuffer_passed
    failed += cbuffer_failed

    from p1_regression_tests import run_p1_regression_tests
    p1_passed, p1_failed = run_p1_regression_tests(bwslc, output_dir / "p1_validation")
    passed += p1_passed
    failed += p1_failed

    from register_namespace_tests import run_register_namespace_tests
    register_passed, register_failed = run_register_namespace_tests(
        bwslc, output_dir / "register_namespace",
        equiv_runner_path(root) if args.equivalence else None)
    passed += register_passed
    failed += register_failed

    from arena_growth_tests import run_arena_growth_tests
    arena_passed, arena_failed = run_arena_growth_tests(bwslc, output_dir / "arena_growth")
    passed += arena_passed
    failed += arena_failed

    from compiler_regression_tests import run_compiler_regression_suite
    comp_passed, comp_failed = run_compiler_regression_suite(bwslc, verbose)
    passed += comp_passed
    failed += comp_failed

    from wide_type_tests import run_wide_type_tests
    wide_passed, wide_failed, wide_skipped = run_wide_type_tests(
        bwslc, equiv_runner_path(root) if args.equivalence else None,
        metal=metal_validation, glsl=glsl_validation, dxc=DXC if hlsl_validation else None)
    passed += wide_passed
    failed += wide_failed
    skipped += wide_skipped

    if metal_validation:
        from resource_p1_tests import run_resource_p1_suite
        resource_passed, resource_failed = run_resource_p1_suite(bwslc, output_dir, verbose)
        from resource_remaining_tests import run_resource_remaining_suite
        remaining_passed, remaining_failed = run_resource_remaining_suite(bwslc, output_dir, verbose)
        resource_passed += remaining_passed
        resource_failed += remaining_failed
        passed += resource_passed
        failed += resource_failed

    if gles_validation:
        from gles_regression_tests import run_gles_regression_tests
        gles_reg_passed, gles_reg_failed = run_gles_regression_tests(
            bwslc, output_dir / "gles_regressions",
            equiv_runner_path(root) if args.equivalence else None)
        passed += gles_reg_passed
        failed += gles_reg_failed

    equiv_passed = equiv_failed = 0
    if args.equivalence:
        runner = equiv_runner_path(root)
        if not runner.exists():
            print(f"{YELLOW}Warning: equiv_runner not found at {runner}. Build with `make equiv_runner`.{NC}")
            equiv_failed += 1
        elif not has_hlsl_tooling() or not has_glsl_tooling():
            print(f"{YELLOW}Warning: equivalence tests require both dxc and glslangValidator on PATH{NC}")
            equiv_failed += 1
        else:
            equiv_passed, equiv_failed = run_equivalence_suite(
                root, bwslc, runner, modules_dir, verbose,
                spirv_val=spirv_val,
            )

    print()
    print("========================================")
    print(f"Results: {passed} passed, {failed} failed, {skipped} skipped")
    if metal_validation:
        print(f"Metal:   {metal_passed} compiled, {metal_failed} failed")
    if hlsl_validation:
        print(f"HLSL:    {hlsl_passed} compiled, {hlsl_failed} failed")
    if glsl_validation:
        print(f"GLSL:    {glsl_passed} compiled, {glsl_failed} failed")
    if gles_validation:
        print(f"GLES:    {gles_passed} compiled, {gles_failed} failed")
    if update_golden:
        print(f"Golden:  {golden_updated} files updated")
    elif (golden_passed + golden_failed) > 0:
        print(f"Golden:  {golden_passed} matched, {golden_failed} differ")
    print("========================================")

    if args.equivalence:
        print(f"Equiv:   {equiv_passed} passed, {equiv_failed} failed")

    backend_failed = metal_failed + hlsl_failed + glsl_failed + gles_failed
    return 1 if failed > 0 or backend_failed > 0 or golden_failed > 0 or equiv_failed > 0 else 0


if __name__ == "__main__":
    raise SystemExit(main())
