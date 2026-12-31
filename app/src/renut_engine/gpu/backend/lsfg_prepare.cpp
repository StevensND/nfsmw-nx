// Copyright 2026 StevensND / nfsmw-nx contributors, Bánh Mì
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Port 1120: see lsfg_prepare.h. The peers' lsfg_prepare_renut.cpp in two steps, with the shader block's checks and the
// base's own names for the compiler and the translator in the manifest.
#include "lsfg_prepare.h"

#include "lsfg_dxbc.hpp"

#include <lsfg/common/cache_format.hpp>
#include <lsfg/common/dksh.hpp>
#include <lsfg/common/pe_resources.hpp>
#include <lsfg/common/sha256.hpp>
#include <lsfg/common/spirv_module.hpp>
#include <lsfg/common/translate.hpp>
#include <lsfg/common/version.hpp>

#include <algorithm>
#include <cstring>
#include <utility>

namespace lsfg_prepare {
namespace {

using ::lsfg::ErrorCode;
using ::lsfg::succeeded;
namespace cache = ::lsfg::cache;
namespace shaders = ::lsfg::shaders;
namespace translate = ::lsfg::translate;

[[gnu::cold]] std::string Text(const char *what, ErrorCode code) {
  return std::string(what) + " (" + std::string(::lsfg::error_name(code)) + ")";
}

cache::Revision RevisionOf(std::string_view name) {
  cache::Revision revision{};
  std::memcpy(revision.data(), name.data(), std::min(name.size(), revision.size()));
  return revision;
}

// A binding's number within its kind (lsfg-deko3d numbers the kinds 16 apart).
bool Ordinal(uint32_t binding, uint32_t base, uint8_t &out) {
  if (binding < base || binding - base >= shaders::binding_range)
    return false;
  out = uint8_t(binding - base);
  return true;
}

bool SlotOf(const translate::SlotAssignment &from, cache::SlotEntry &out) {
  out = cache::SlotEntry{};
  out.slot = uint8_t(from.slot);
  switch (from.kind) {
    case translate::SlotKind::uniform_buffer:
      out.kind = uint8_t(cache::SlotKind::uniform_buffer);
      return Ordinal(from.spirv_binding, shaders::binding_base_uniform_buffer, out.ordinal);
    case translate::SlotKind::texture:
      out.kind = uint8_t(cache::SlotKind::texture);
      if (from.uses_dummy_sampler)
        out.sampler_ordinal = cache::introduced_sampler;
      else if (!Ordinal(from.spirv_sampler_binding, shaders::binding_base_sampler, out.sampler_ordinal))
        return false;
      return Ordinal(from.spirv_binding, shaders::binding_base_image, out.ordinal);
    case translate::SlotKind::storage_image:
      out.kind = uint8_t(cache::SlotKind::storage_image);
      return Ordinal(from.spirv_binding, shaders::binding_base_storage_image, out.ordinal);
  }
  return false;
}

}  // namespace

[[gnu::cold]] bool Extract(std::span<const uint8_t> dll, bool performance, Source &out, std::string &error) {
  out = Source{};
  error.clear();
  if (dll.size() < kMinDllBytes || dll.size() > kMaxDllBytes) {
    error = "not a Lossless.dll by its size";
    return false;
  }
  std::vector<uint8_t> converted;
  const lsfg_dxbc::Form form = lsfg_dxbc::with_spirv(dll, converted, error);
  if (form == lsfg_dxbc::Form::kNone) {
    if (error.empty())
      error = "no LSFG shaders";
    return false;
  }
  out.from_dxbc = form == lsfg_dxbc::Form::kConverted;
  const std::span<const uint8_t> image = out.from_dxbc ? std::span<const uint8_t>(converted) : dll;

  ::lsfg::pe::ResourceTable table;
  if (const ErrorCode code = ::lsfg::pe::enumerate_resources(image, table); !succeeded(code)) {
    error = Text("its resources cannot be read", code);
    return false;
  }
  if (const ErrorCode code = shaders::identify(image, table.resources, out.set); !succeeded(code)) {
    error = Text("no LSFG shaders known here", code);
    return false;
  }
  std::vector<shaders::ModuleRequest> requests;
  if (const ErrorCode code = shaders::required_modules(out.set, shaders::Precision::high, performance, requests);
      !succeeded(code)) {
    error = Text("no list of its shaders", code);
    return false;
  }
  for (const shaders::ModuleRequest &request : requests) {
    const auto resource = std::find_if(table.resources.begin(), table.resources.end(), [&](const ::lsfg::pe::Resource &r) {
      return r.type == ::lsfg::pe::resource_type_rcdata && r.id == request.resource_id;
    });
    const std::span<const uint8_t> bytes =
        resource == table.resources.end() ? std::span<const uint8_t>() : ::lsfg::pe::resource_data(image, *resource);
    if (bytes.empty()) {
      error = "shader " + std::to_string(request.resource_id) + " is missing";
      return false;
    }
    out.modules.push_back({std::string(request.name), request.block_index, request.resource_id,
                           std::vector<uint8_t>(bytes.begin(), bytes.end())});
  }
  out.dll_hash = ::lsfg::sha256(dll);
  out.dll_size = dll.size();
  out.performance = performance;
  return true;
}

[[gnu::cold]] bool Compile(const Source &source, const Hooks &hooks, ::lsfg::prepare::Result &out, std::string &error) {
  out = ::lsfg::prepare::Result{};
  error.clear();
  if (source.modules.empty() || source.modules.size() > cache::max_passes || !hooks.compile) {
    error = "nothing to compile";
    return false;
  }
  // The manifest names one chain; the generator builds its own for its size and flow from the same modules (FrameGen).
  ::lsfg::graph::Config config;
  config.performance = source.performance;
  if (const ErrorCode code = ::lsfg::graph::build(config, out.contents.graph); !succeeded(code)) {
    error = Text("no chain", code);
    return false;
  }
  const translate::Options options;
  out.set = source.set;
  out.dll_hash = source.dll_hash;
  // Their bytes stay where they are: contents.passes point at them.
  out.modules.reserve(source.modules.size());
  std::vector<cache::PassEntry> entries;
  std::vector<cache::SlotEntry> all_slots;

  for (const Source::Module &module : source.modules) {
    if (hooks.cancel && hooks.cancel->load(std::memory_order_relaxed)) {
      error = "stopped";
      return false;
    }
    const std::string which = "shader " + std::to_string(module.resource_id);
    ::lsfg::spirv::Inventory inventory;
    if (const ErrorCode code = ::lsfg::spirv::inspect_bytes(module.spirv, inventory); !succeeded(code)) {
      error = Text((which + " is not one of a kind known here").c_str(), code);
      return false;
    }
    const ::lsfg::spirv::DescriptorCounts counts = ::lsfg::spirv::count_descriptors(inventory);
    translate::Module translated;
    if (const ErrorCode code = translate::to_glsl(module.spirv, options, translated); !succeeded(code)) {
      error = Text((which + " cannot be translated").c_str(), code);
      return false;
    }
    std::vector<uint8_t> dksh;
    std::string log;
    if (!hooks.compile(translated.glsl, dksh, log)) {
      error = which + " does not compile: " + log.substr(0, 512);
      return false;
    }
    ::lsfg::dksh::ComputeProgram program;
    if (const ErrorCode code = ::lsfg::dksh::validate(dksh, program); !succeeded(code)) {
      error = Text((which + ": the compiler's output is not usable").c_str(), code);
      return false;
    }
    std::vector<cache::SlotEntry> slots;
    for (const translate::SlotAssignment &assignment : translated.slots) {
      cache::SlotEntry slot;
      if (!SlotOf(assignment, slot)) {
        error = which + " has a binding of an unknown number";
        return false;
      }
      slots.push_back(slot);
    }

    cache::PassEntry entry{};
    entry.resource_id = module.resource_id;
    entry.block_index = module.block_index;
    entry.dksh_size = uint32_t(dksh.size());
    entry.scratch_memory_bytes = program.per_warp_scratch_bytes;
    entry.dksh_hash = ::lsfg::sha256(dksh);
    entry.workgroup_x = uint16_t(program.block_dim_x);
    entry.workgroup_y = uint16_t(program.block_dim_y);
    entry.workgroup_z = uint16_t(program.block_dim_z);
    entry.image_count = counts.separate_images;
    entry.storage_image_count = counts.storage_images;
    entry.sampler_count = counts.samplers;
    entry.uniform_buffer_count = counts.uniform_buffers;
    entry.texture_slot_count = translated.texture_count;
    entry.slot_first = uint32_t(all_slots.size());
    entry.slot_count = uint32_t(slots.size());
    entry.register_count = program.gprs;
    entry.shared_memory_bytes = program.shared_memory_bytes;
    entries.push_back(entry);
    all_slots.insert(all_slots.end(), slots.begin(), slots.end());

    out.modules.push_back(std::move(dksh));
    const std::vector<uint8_t> &stored = out.modules.back();
    out.contents.passes.push_back(
        {.entry = entry, .slots = std::move(slots), .dksh = std::span<const uint8_t>(stored.data(), stored.size())});
    if (hooks.progress)
      hooks.progress(uint32_t(out.modules.size()), uint32_t(source.modules.size()), module.name);
  }

  cache::ManifestHeader &header = out.contents.header;
  cache::initialize(header);
  header.dll_hash = source.dll_hash;
  header.dll_size = source.dll_size;
  header.spirv_cross_revision = RevisionOf("renut-nx-on-switch");
  header.uam_revision = RevisionOf("renut-nx-uam");
  header.translation_options = options.glsl_version;
  header.shader_first_resource_id = source.set.first_resource_id;
  header.shader_block_size = source.set.block_size;
  header.shader_precision = uint32_t(cache::Precision::high);
  header.options = cache::pack_options(cache::Precision::high, config);
  header.pass_count = uint32_t(entries.size());
  header.slot_count = uint32_t(all_slots.size());
  cache::describe(header, out.contents.graph);
  if (const ErrorCode code = cache::validate(header, entries, all_slots, out.contents.graph); !succeeded(code)) {
    error = Text("the manifest does not hold", code);
    return false;
  }
  return true;
}

}  // namespace lsfg_prepare
