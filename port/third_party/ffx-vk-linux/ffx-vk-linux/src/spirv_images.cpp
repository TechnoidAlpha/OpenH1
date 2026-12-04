#include "spirv_images.h"

#include <spirv-tools/libspirv.h>
#include <spirv/unified1/spirv.hpp11>

#include <algorithm>
#include <cstring>
#include <map>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace ffxvk {
namespace {

using Op = spv::Op;
struct Instruction {
    std::vector<uint32_t> words;
    std::vector<uint16_t> references;
    uint32_t type = 0;
    uint32_t result = 0;
    Op op() const { return static_cast<Op>(words[0] & 0xffff); }
};

spv_result_t instruction(void* data, const spv_parsed_instruction_t* parsed) {
    Instruction item{{parsed->words, parsed->words + parsed->num_words}, {}, parsed->type_id, parsed->result_id};
    for (uint16_t i = 0; i < parsed->num_operands; ++i) {
        const auto& operand = parsed->operands[i];
        // The parser distinguishes IDs from literals, including mixed image operands and
        // switch cases. Replacing words by numeric value would corrupt unrelated literals.
        if (operand.type == SPV_OPERAND_TYPE_ID || operand.type == SPV_OPERAND_TYPE_TYPE_ID ||
            operand.type == SPV_OPERAND_TYPE_SCOPE_ID || operand.type == SPV_OPERAND_TYPE_MEMORY_SEMANTICS_ID)
            item.references.push_back(operand.offset);
    }
    static_cast<std::vector<Instruction>*>(data)->push_back(std::move(item));
    return SPV_SUCCESS;
}

void emit(std::vector<uint32_t>& output, Op op, std::initializer_list<uint32_t> operands) {
    output.push_back((uint32_t(operands.size() + 1) << 16) | uint32_t(op));
    output.insert(output.end(), operands);
}

bool mergeable(Op op) {
    // These non-aggregate types must have unique declarations. Aggregate types can have
    // meaningful separate identities (and member decorations), so leave those distinct.
    return op == Op::OpTypeImage || op == Op::OpTypeSampledImage || op == Op::OpTypePointer ||
           op == Op::OpTypeFunction;
}

bool readImage(Op op) {
    return uint32_t(op) >= uint32_t(Op::OpImageSampleImplicitLod) &&
           uint32_t(op) <= uint32_t(Op::OpImageRead);
}

ImageRewrite invalid(std::string message) {
    return {ImageRewriteStatus::Invalid, {}, std::move(message)};
}

} // namespace

ImageRewrite rewriteHalfImageTypes(std::span<const uint32_t> code, bool driverCompatibility,
                                   bool cooperativeMatrixMaintenance1, bool fsr3FormatCompatibility) {
    if (code.size() < 5 || code[0] != spv::MagicNumber || !code[3] || code[4])
        return invalid("invalid SPIR-V header");
    std::vector<Instruction> instructions;
    spv_context context = spvContextCreate(SPV_ENV_UNIVERSAL_1_6);
    spv_diagnostic diagnostic = nullptr;
    const auto parsed = spvBinaryParse(context, &instructions, code.data(), code.size(), nullptr, instruction, &diagnostic);
    std::string problem = diagnostic && diagnostic->error ? diagnostic->error : "invalid SPIR-V instruction stream";
    spvDiagnosticDestroy(diagnostic);
    spvContextDestroy(context);
    if (parsed != SPV_SUCCESS) return invalid(problem);

    std::unordered_set<uint32_t> halves;
    std::unordered_set<uint32_t> defined;
    std::unordered_map<uint32_t, uint32_t> valueTypes;
    std::unordered_map<uint32_t, const Instruction*> types;
    std::unordered_set<uint32_t> capabilities;
    uint32_t full = 0;
    bool hasHalfImages = false;
    for (const auto& i : instructions) {
        if (i.result && (i.result >= code[3] || !defined.insert(i.result).second))
            return invalid("SPIR-V result ID is duplicated or exceeds the header bound");
        for (auto offset : i.references)
            if (!i.words[offset] || i.words[offset] >= code[3]) return invalid("SPIR-V ID exceeds the header bound");
        if (i.type) valueTypes[i.result] = i.type;
        if (i.result && !i.type) types[i.result] = &i;
        if (i.op() == Op::OpCapability) capabilities.insert(i.words[1]);
        if (i.op() == Op::OpTypeFloat && i.words.size() == 3) {
            if (i.words[2] == 16) halves.insert(i.result);
            if (i.words[2] == 32) full = i.result;
        }
    }
    for (const auto& i : instructions)
        if (i.op() == Op::OpTypeImage && halves.contains(i.words[2])) hasHalfImages = true;

    std::unordered_set<uint32_t> deadImages;
    if (driverCompatibility) {
        for (const auto& i : instructions) {
            if (i.op() != Op::OpVariable || i.words.size() != 4 ||
                i.words[3] != uint32_t(spv::StorageClass::Function) || !types.contains(i.type)) continue;
            const auto& pointer = *types.at(i.type);
            if (pointer.op() == Op::OpTypePointer && types.contains(pointer.words[3]) &&
                types.at(pointer.words[3])->op() == Op::OpTypeImage) deadImages.insert(i.result);
        }
        // Storing an opaque image handle is invalid in Vulkan. A function local
        // used only as the destination of plain stores can be removed with them.
        for (const auto& i : instructions)
            for (auto offset : i.references)
                if (!(offset == 1 && (i.op() == Op::OpName ||
                                    (i.op() == Op::OpStore && i.words.size() == 3))))
                    deadImages.erase(i.words[offset]);
    }
    const auto removeDeadImage = [&](const Instruction& i) {
        return (i.op() == Op::OpVariable && deadImages.contains(i.result)) ||
               ((i.op() == Op::OpStore || i.op() == Op::OpName) && deadImages.contains(i.words[1]));
    };

    constexpr auto nvConversions = uint32_t(spv::Capability::CooperativeMatrixConversionsNV);
    constexpr auto extConversions = uint32_t(spv::Capability::CooperativeMatrixConversionsEXT);
    constexpr std::string_view nvMatrix2 = "SPV_NV_cooperative_matrix2";
    constexpr char extMaintenance1[] = "SPV_EXT_cooperative_matrix_maintenance1";
    const auto hasExtension = [](const Instruction& i, std::string_view name) {
        return i.op() == Op::OpExtension && name == reinterpret_cast<const char*>(i.words.data() + 1);
    };
    // These SDK modules use the NV extension only for matrix conversions.
    // Keep modules with other NV operations or capabilities on their original path.
    const bool promoteConversions = cooperativeMatrixMaintenance1 && capabilities.contains(nvConversions) &&
        std::any_of(instructions.begin(), instructions.end(), [&](const auto& i) { return hasExtension(i, nvMatrix2); }) &&
        !std::any_of(instructions.begin(), instructions.end(), [](const auto& i) {
            if (i.op() == Op::OpCooperativeMatrixTransposeNV) return true;
            if (i.op() != Op::OpCapability) return false;
            switch (static_cast<spv::Capability>(i.words[1])) {
            case spv::Capability::CooperativeMatrixReductionsNV:
            case spv::Capability::CooperativeMatrixPerElementOperationsNV:
            case spv::Capability::CooperativeMatrixTensorAddressingNV:
            case spv::Capability::CooperativeMatrixBlockLoadsNV:
                return true;
            default:
                return false;
            }
        });
    const bool hasExtMaintenance1 = promoteConversions && std::any_of(instructions.begin(), instructions.end(),
        [&](const auto& i) { return hasExtension(i, extMaintenance1); });
    const auto emitInstruction = [&](std::vector<uint32_t>& output, const Instruction& i) {
        if (removeDeadImage(i)) return;
        if (promoteConversions && i.op() == Op::OpCapability && i.words[1] == nvConversions) {
            if (!capabilities.contains(extConversions)) emit(output, Op::OpCapability, {extConversions});
        } else if (promoteConversions && hasExtension(i, nvMatrix2)) {
            if (hasExtMaintenance1) return;
            constexpr size_t count = 1 + (sizeof(extMaintenance1) + sizeof(uint32_t) - 1) / sizeof(uint32_t);
            const size_t start = output.size();
            output.resize(start + count);
            output[start] = (uint32_t(count) << 16) | uint32_t(Op::OpExtension);
            std::memcpy(output.data() + start + 1, extMaintenance1, sizeof(extMaintenance1));
        } else {
            output.insert(output.end(), i.words.begin(), i.words.end());
        }
    };

    std::unordered_set<uint32_t> formatless;
    if (driverCompatibility) {
        // The driver's postpass declares this UNORM recurrent-state image as
        // Rgba32f. SDK FSR 3 also shares type declarations across bindings with
        // different view formats. For those types, use the format of the actual view.
        constexpr std::string_view fsr3Images[] = {
            "rw_accumulation", "rw_current_luma", "rw_dilated_motion_vectors", "rw_dilated_reactive_masks",
            "rw_farthest_depth", "rw_farthest_depth_mip1", "rw_internal_upscaled_color", "rw_luma_history",
            "rw_luma_instability", "rw_new_locks", "rw_shading_change", "rw_spd_mip0", "rw_spd_mip1",
            "rw_spd_mip2", "rw_spd_mip3", "rw_spd_mip4", "rw_spd_mip5", "rw_upscaled_output",
        };
        for (const auto& i : instructions) {
            if (i.op() != Op::OpName) continue;
            const std::string_view name = reinterpret_cast<const char*>(i.words.data() + 2);
            const bool fsr3Image = fsr3FormatCompatibility &&
                std::ranges::find(fsr3Images, name) != std::end(fsr3Images);
            if (!fsr3Image && name != "rw_recurrent_0") continue;
            if (!valueTypes.contains(i.words[1]) || !types.contains(valueTypes.at(i.words[1]))) continue;
            const auto& pointer = *types.at(valueTypes.at(i.words[1]));
            if (pointer.op() != Op::OpTypePointer || !types.contains(pointer.words[3])) continue;
            const auto& image = *types.at(pointer.words[3]);
            if (image.op() != Op::OpTypeImage || image.words[7] != 2) continue;
            const auto format = static_cast<spv::ImageFormat>(image.words[8]);
            if (format == spv::ImageFormat::Rgba32f ||
                (fsr3Image && (format == spv::ImageFormat::R32f || format == spv::ImageFormat::Rg32f)))
                formatless.insert(image.result);
        }
    }
    std::unordered_set<uint32_t> paddedWrites;
    if (driverCompatibility) {
        for (const auto& i : instructions) {
            if (i.op() != Op::OpImageWrite || !valueTypes.contains(i.words[3]) || !valueTypes.contains(i.words[1])) continue;
            const uint32_t texelType = valueTypes.at(i.words[3]);
            const uint32_t imageType = valueTypes.at(i.words[1]);
            if (!types.contains(texelType) || !types.contains(imageType)) continue;
            const auto& texel = *types.at(texelType);
            const auto& image = *types.at(imageType);
            // Four components also cover formatless RGBA views. Additional components
            // are ignored by narrower views, preserving the original first channels.
            if (texel.op() == Op::OpTypeVector && texel.words[3] == 3 && image.op() == Op::OpTypeImage &&
                image.words[7] == 2 && types.contains(texel.words[2]) && types.at(texel.words[2])->op() == Op::OpTypeFloat &&
                (types.at(texel.words[2])->words[2] == 16 || types.at(texel.words[2])->words[2] == 32))
                paddedWrites.insert(i.words[3]);
        }
    }
    if (!hasHalfImages && formatless.empty() && paddedWrites.empty()) {
        if (deadImages.empty() && !promoteConversions) return {};
        ImageRewrite output{ImageRewriteStatus::Rewritten, {code.begin(), code.begin() + 5}, {}};
        for (const auto& i : instructions) emitInstruction(output.words, i);
        return output;
    }

    // Keep generated IDs below SPIR-V's maximum bound and guard hostile input overflow.
    uint32_t next = code[3];
    constexpr uint32_t maxBound = 0x3fffff;
    if (next >= maxBound || instructions.size() > (maxBound - next - 1) / 5)
        return invalid("SPIR-V ID space cannot accommodate image conversions");
    const bool newFloat = !full;
    if (newFloat) full = next++;
    std::unordered_map<uint32_t, uint32_t> promoted;
    for (uint32_t half : halves) promoted[half] = full;
    std::map<uint32_t, uint32_t> fullVectors;
    for (const auto& i : instructions)
        if (i.op() == Op::OpTypeVector && i.words[2] == full) fullVectors[i.words[3]] = i.result;
    std::vector<uint32_t> newVectors;
    for (const auto& i : instructions) {
        if (i.op() != Op::OpTypeVector || !halves.contains(i.words[2])) continue;
        auto [it, inserted] = fullVectors.try_emplace(i.words[3], next);
        if (inserted) {
            ++next;
            emit(newVectors, Op::OpTypeVector, {it->second, full, i.words[3]});
        }
        promoted[i.result] = it->second;
    }
    uint32_t paddingType = 0, alpha = 0;
    if (!paddedWrites.empty()) {
        auto [it, inserted] = fullVectors.try_emplace(4, next);
        paddingType = it->second;
        if (inserted) {
            ++next;
            emit(newVectors, Op::OpTypeVector, {paddingType, full, 4});
        }
        for (const auto& i : instructions)
            if (i.op() == Op::OpConstant && i.type == full && i.words.size() == 4 && i.words[3] == 0x3f800000) alpha = i.result;
        if (!alpha) {
            alpha = next++;
            emit(newVectors, Op::OpConstant, {full, alpha, 0x3f800000});
        }
    }

    // A sparse image result is a struct containing both residency and texel data. It needs
    // reconstruction rather than a scalar/vector FConvert; refuse instead of emitting an
    // invalid or subtly altered shader. The FSR upscaler's ordinary image IO is supported.
    std::unordered_set<uint32_t> sparseHalfTypes;
    for (const auto& i : instructions) {
        if (i.op() == Op::OpTypeStruct)
            for (size_t n = 2; n < i.words.size(); ++n)
                if (promoted.contains(i.words[n])) sparseHalfTypes.insert(i.result);
    }
    for (const auto& i : instructions) {
        const uint32_t op = uint32_t(i.op());
        if (((op >= 305 && op <= 315) || i.op() == Op::OpImageSparseRead) && sparseHalfTypes.contains(i.type))
            return invalid("sparse half-image IO is not supported");
        if (i.op() == Op::OpImageTexelPointer) {
            for (const auto& type : instructions)
                if (type.result == i.type && type.op() == Op::OpTypePointer && promoted.contains(type.words[3]))
                    return invalid("half-image texel pointers are not supported");
        }
    }
    for (auto& i : instructions)
        if (i.op() == Op::OpTypeImage && halves.contains(i.words[2])) i.words[2] = full;
    for (auto& i : instructions)
        if (formatless.contains(i.result)) i.words[8] = uint32_t(spv::ImageFormat::Unknown);

    // Image promotion can collapse formerly distinct image, sampled-image and pointer
    // declarations. Canonicalize them and every actual ID reference to their old types.
    std::unordered_map<uint32_t, uint32_t> aliases;
    const auto resolve = [&](uint32_t id) {
        while (aliases.contains(id)) id = aliases.at(id);
        return id;
    };
    bool changed;
    do {
        changed = false;
        std::map<std::vector<uint32_t>, uint32_t> canonical;
        for (auto& i : instructions) {
            for (auto offset : i.references) i.words[offset] = resolve(i.words[offset]);
            if (!mergeable(i.op()) || aliases.contains(i.result)) continue;
            std::vector<uint32_t> key{i.words[0]};
            key.insert(key.end(), i.words.begin() + 2, i.words.end());
            auto [it, unique] = canonical.try_emplace(std::move(key), i.result);
            if (!unique) { aliases[i.result] = it->second; changed = true; }
        }
    } while (changed);

    ImageRewrite output{ImageRewriteStatus::Rewritten, {code.begin(), code.begin() + 5}, {}};
    if (!formatless.empty()) {
        for (const auto capability : {spv::Capability::StorageImageReadWithoutFormat, spv::Capability::StorageImageWriteWithoutFormat})
            if (!capabilities.contains(uint32_t(capability))) emit(output.words, Op::OpCapability, {uint32_t(capability)});
    }
    bool floatAdded = !newFloat, vectorsAdded = newVectors.empty();
    for (auto& i : instructions) {
        for (auto offset : i.references) i.words[offset] = resolve(i.words[offset]);
        if (aliases.contains(i.result)) continue;
        if (i.op() == Op::OpTypeImage && !floatAdded) {
            emit(output.words, Op::OpTypeFloat, {full, 32});
            floatAdded = true;
        }
        if (i.op() == Op::OpFunction && !vectorsAdded) {
            output.words.insert(output.words.end(), newVectors.begin(), newVectors.end());
            vectorsAdded = true;
        }
        if (readImage(i.op()) && promoted.contains(i.type)) {
            const uint32_t temporary = next++;
            i.words[1] = promoted.at(i.type);
            i.words[2] = temporary;
            output.words.insert(output.words.end(), i.words.begin(), i.words.end());
            emit(output.words, Op::OpFConvert, {i.type, i.result, temporary});
        } else if (i.op() == Op::OpImageWrite) {
            const uint32_t originalTexel = i.words[3];
            if (valueTypes.contains(originalTexel) && promoted.contains(valueTypes.at(originalTexel))) {
                const uint32_t temporary = next++;
                emit(output.words, Op::OpFConvert, {promoted.at(valueTypes.at(originalTexel)), temporary, originalTexel});
                i.words[3] = temporary;
            }
            if (paddedWrites.contains(originalTexel)) {
                const uint32_t temporary = next++;
                emit(output.words, Op::OpCompositeConstruct, {paddingType, temporary, i.words[3], alpha});
                i.words[3] = temporary;
            }
            output.words.insert(output.words.end(), i.words.begin(), i.words.end());
        } else {
            emitInstruction(output.words, i);
        }
    }
    if (!vectorsAdded) output.words.insert(output.words.end(), newVectors.begin(), newVectors.end());
    output.words[3] = next;
    return output;
}

} // namespace ffxvk
