/**
 * @file        codegen/codegen_writer.cpp
 * @brief       Consolidated codegen output writer
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/codegen/codegen_writer.h>
#include "codegen_flags.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <map>
#include <cstdlib>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include <fmt/format.h>
#include <fstream>
#include <inja/inja.hpp>

#include <rex/codegen/function_graph.h>
#include "args_in_registers.h"
#include <rex/codegen/output_partition.h>
#include <rex/codegen/template_registry.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/export_resolver.h>

#include "codegen_logging.h"
#include "file_io.h"
#include "template_registry_internal.h"

namespace {

nlohmann::json buildTemplateData(const rex::codegen::CodegenContext& ctx,
                                 const std::vector<const rex::codegen::FunctionNode*>& functions,
                                 const std::unordered_map<uint32_t, std::string>& rexcrtByAddr) {
  const auto& cfg = ctx.Config();

  // Compute code_base and code_size from binary sections
  size_t codeMin = ~size_t(0);
  size_t codeMax = 0;
  for (const auto& section : ctx.binary().sections()) {
    // nfsmw (2026-12-17): the config's [[extra_code]] (section ".extra") stays out of the code range: the dispatch
    // table at the image end is two bytes per byte of code, and the extra code is only called directly.
    if (section.executable && section.name != ".extra") {
      if (section.baseAddress < codeMin)
        codeMin = section.baseAddress;
      if ((section.baseAddress + section.size) > codeMax)
        codeMax = section.baseAddress + section.size;
    }
  }

  // Build functions JSON array
  nlohmann::json functionsJson = nlohmann::json::array();
  for (const auto* fn : functions) {
    std::string funcName;
    bool isRexcrt = false;

    auto crtIt = rexcrtByAddr.find(static_cast<uint32_t>(fn->base()));
    if (crtIt != rexcrtByAddr.end()) {
      funcName = crtIt->second;
      isRexcrt = true;
    } else if (fn->base() == ctx.analysisState().entryPoint) {
      funcName = "xstart";
    } else if (!fn->name().empty()) {
      funcName = fn->name();
    } else {
      funcName = fmt::format("sub_{:08X}", fn->base());
    }

    functionsJson.push_back({
        {"address", fmt::format("0x{:X}", fn->base())},
        {"name", funcName},
        {"is_rexcrt", isRexcrt},
        // nfsmw (2026-12-17): also the functions past the code range ([[extra_code]]): not in the dispatch table.
        {"below_code_base", (fn->base() < codeMin || fn->base() >= codeMax)},
        {"is_import", fn->authority() == rex::codegen::FunctionAuthority::IMPORT},
    });
  }

  // Build config flags
  nlohmann::json configFlags = {
      {"skip_lr", cfg.skipLr},
      {"ctr_as_local", cfg.ctrAsLocalVariable},
      {"xer_as_local", cfg.xerAsLocalVariable},
      {"reserved_as_local", cfg.reservedRegisterAsLocalVariable},
      {"skip_msr", cfg.skipMsr},
      {"cr_as_local", cfg.crRegistersAsLocalVariables},
      {"non_argument_as_local", cfg.nonArgumentRegistersAsLocalVariables},
      {"non_volatile_as_local", cfg.nonVolatileRegistersAsLocalVariables},
  };

  return {
      {"project", cfg.projectName},
      {"image_base", fmt::format("0x{:X}", ctx.binary().baseAddress())},
      {"image_size", fmt::format("0x{:X}", ctx.binary().imageSize())},
      {"code_base", fmt::format("0x{:X}", codeMin)},
      {"code_size", fmt::format("0x{:X}", codeMax - codeMin)},
      // street12-nx (2026-11-28): a relocated dispatch table (project_recompiler.cpp), "" when at the image end.
      {"function_table_moved", ctx.functionTableBase() != 0},
      {"function_table_base",
       ctx.functionTableBase() ? fmt::format("0x{:X}", ctx.functionTableBase()) : std::string()},
      {"rexcrt_heap", cfg.rexcrtFunctions.contains("RtlAllocateHeap") ? 1 : 0},
      {"thunk_reserve_size", fmt::format("0x{:X}", 0x10000u)},
      {"has_dll_modules", ctx.hasDllModules()},
      {"is_dll", ctx.isDllModule()},
      {"config_flags", configFlags},
      {"functions", functionsJson},
      {"recomp_files", nlohmann::json::array()},
      {"register_files", nlohmann::json::array()},
      {"register_shards", nlohmann::json::array()},
      {"has_register_shards", false},
  };
}

}  // namespace

namespace rex::codegen {

bool IsGeneratedOutputName(std::string_view filename, std::string_view projectName) {
  auto dot = filename.rfind('.');
  if (dot == std::string_view::npos)
    return false;
  auto ext = filename.substr(dot);
  if (ext != ".cpp" && ext != ".h" && ext != ".cmake")
    return false;

  if (filename == "sources.cmake")
    return true;

  constexpr std::array<std::string_view, 4> kPrefixes{"ppc_recomp", "ppc_func_mapping",
                                                      "function_table_init", "ppc_config"};
  for (auto prefix : kPrefixes) {
    if (filename.starts_with(prefix))
      return true;
  }

  std::string projectPrefix(projectName);
  projectPrefix += '_';
  return filename.starts_with(projectPrefix);
}

constexpr size_t kOutputBufferReserveSize = 32 * 1024 * 1024;  // 32 MB

CodegenWriter::CodegenWriter(CodegenContext& ctx, Runtime* runtime)
    : ctx_(ctx), runtime_(runtime) {}

// Convenience accessors
FunctionGraph& CodegenWriter::graph() {
  return ctx_.graph;
}
const FunctionGraph& CodegenWriter::graph() const {
  return ctx_.graph;
}
const BinaryView& CodegenWriter::binary() const {
  return ctx_.binary();
}
RecompilerConfig& CodegenWriter::config() {
  return ctx_.Config();
}
const RecompilerConfig& CodegenWriter::config() const {
  return ctx_.Config();
}
AnalysisState& CodegenWriter::analysisState() {
  return ctx_.analysisState();
}
const AnalysisState& CodegenWriter::analysisState() const {
  return ctx_.analysisState();
}

bool CodegenWriter::write(bool force) {
  deletedFiles_.clear();
  writtenFiles_.clear();
  unchangedFiles_.clear();

  // --- Validation gate (from recompile.cpp) ---
  if (ctx_.errors.HasErrors() && !force) {
    REXCODEGEN_ERROR("Code generation blocked: {} validation errors. Use --force to override.",
                     ctx_.errors.Count());
    return false;
  }

  // --- Output directory setup (from recompile.cpp) ---
  std::filesystem::path outputPath = ctx_.configDir() / config().outDirectoryPath;
  REXCODEGEN_TRACE("Output path: {}", outputPath.string());
  std::filesystem::create_directories(outputPath);

  // --- Everything below from recompiler.cpp recompile() ---
  REXCODEGEN_TRACE("Recompile: starting");
  out.reserve(kOutputBufferReserveSize);

  // Build sorted function list from graph
  std::vector<const FunctionNode*> functions;
  functions.reserve(graph().functionCount());
  for (const auto& [addr, node] : graph().functions()) {
    functions.push_back(node.get());
  }
  std::sort(functions.begin(), functions.end(),
            [](const auto* a, const auto* b) { return a->base() < b->base(); });

  // Build rexcrt reverse map and rename graph nodes
  std::unordered_map<uint32_t, std::string> rexcrtByAddr;
  for (const auto& [name, addr] : config().rexcrtFunctions) {
    auto crtName = fmt::format("rexcrt_{}", name);
    rexcrtByAddr[addr] = crtName;
    if (auto* node = graph().getFunction(addr)) {
      node->setName(std::move(crtName));
    }
  }

  const std::string& projectName = config().projectName;

  TemplateRegistry registry;
  if (!config().templateDir.empty())
    registry.loadOverrides(config().templateDir);

  auto tmplData = buildTemplateData(ctx_, functions, rexcrtByAddr);

  // Generate {project}_pch.h (config + macros, stable enough to precompile)
  REXCODEGEN_TRACE("Recompile: generating {}_pch.h", projectName);
  out = renderWithJson(registry, "codegen/pch_h", tmplData);
  SaveCurrentOutData(fmt::format("{}_pch.h", projectName));

  // Generate {project}_funcs.h (every guest function declaration)
  REXCODEGEN_TRACE("Recompile: generating {}_funcs.h", projectName);
  out = renderWithJson(registry, "codegen/funcs_h", tmplData);
  SaveCurrentOutData(fmt::format("{}_funcs.h", projectName));

  // Generate {project}_init.h (the full surface, for init.cpp and consumers)
  REXCODEGEN_TRACE("Recompile: generating {}_init.h", projectName);
  out = renderWithJson(registry, "codegen/init_h", tmplData);
  SaveCurrentOutData(fmt::format("{}_init.h", projectName));

  // Generate {project}_init.cpp (PPCImageConfig + PPCFuncMappings)
  REXCODEGEN_TRACE("Recompile: generating {}_init.cpp", projectName);
  out = renderWithJson(registry, "codegen/init_cpp", tmplData);
  SaveCurrentOutData(fmt::format("{}_init.cpp", projectName));

  // Generate the registration coordinator and optional address-stable shards.
  REXCODEGEN_TRACE("Recompile: generating {}_register.cpp", projectName);
  tmplData["is_dll"] = ctx_.isDllModule();
  auto& registerFiles = tmplData["register_files"];
  registerFiles.push_back(fmt::format("{}_register.cpp", projectName));

  const uint32_t registerShardSpan = REXCVAR_GET(register_shard_span_bytes);
  if (registerShardSpan != 0) {
    std::map<uint32_t, nlohmann::json> shardFunctions;
    const auto& functionsJson = tmplData["functions"];
    for (size_t i = 0; i < functions.size(); ++i) {
      const auto& fn = functionsJson.at(i);
      if (!fn["below_code_base"].get<bool>() || fn["is_import"].get<bool>()) {
        uint32_t shardStart = static_cast<uint32_t>(functions[i]->base()) / registerShardSpan *
                              registerShardSpan;
        shardFunctions[shardStart].push_back(fn);
      }
    }

    tmplData["has_register_shards"] = !shardFunctions.empty();
    for (auto& [shardStart, shardEntries] : shardFunctions) {
      const auto symbol = fmt::format("{}_RegisterFunctions_{:08X}", projectName, shardStart);
      const auto filename = fmt::format("{}_register.{:08X}.cpp", projectName, shardStart);
      auto shardData = tmplData;
      shardData["functions"] = std::move(shardEntries);
      shardData["register_symbol"] = symbol;
      out = renderWithJson(registry, "codegen/register_shard_cpp", shardData);
      SaveCurrentOutData(filename);
      tmplData["register_shards"].push_back({{"symbol", symbol}});
      registerFiles.push_back(filename);
    }
  }

  out = renderWithJson(registry, "codegen/register_cpp", tmplData);
  SaveCurrentOutData(fmt::format("{}_register.cpp", projectName));

  // Filter out imports and rexcrt functions before recompilation
  std::erase_if(functions, [](const FunctionNode* fn) {
    return fn->authority() == FunctionAuthority::IMPORT;
  });
  std::erase_if(functions, [&rexcrtByAddr](const FunctionNode* fn) {
    return rexcrtByAddr.contains(static_cast<uint32_t>(fn->base()));
  });

  // Build EmitContext -- resolver is now properly connected
  EmitContext emitCtx{binary(), config(), graph(),
                      static_cast<uint32_t>(analysisState().entryPoint), nullptr};
  if (runtime_)
    emitCtx.resolver = runtime_->export_resolver();

  REXCODEGEN_TRACE("Recompiling {} functions...", functions.size());

  std::vector<std::string> bodies;
  std::vector<std::string> bodyNames;
  std::vector<FunctionSize> sizes;
  std::vector<std::unordered_set<std::string>> references;
  bodies.reserve(functions.size());
  sizes.reserve(functions.size());
  references.reserve(functions.size());

  const size_t maxFileBytes = REXCVAR_GET(max_file_size_bytes);
  std::unordered_set<std::string> referenced;
  emitCtx.referenced = &referenced;
  for (const auto* fn : functions) {
    referenced.clear();
    std::string code = fn->emitCpp(emitCtx);
    if (code.size() > maxFileBytes) {
      REXCODEGEN_WARN("Function 0x{:08X} is {} bytes, exceeds max_file_size_bytes ({})", fn->base(),
                      code.size(), maxFileBytes);
    }
    sizes.push_back({static_cast<uint32_t>(fn->base()), code.size()});
    bodies.push_back(std::move(code));
    references.push_back(referenced);
    bodyNames.push_back(fn->base() == analysisState().entryPoint
                            ? std::string("xstart")
                            : (!fn->name().empty() ? fn->name() : fmt::format("sub_{:08X}", fn->base())));
  }
  emitCtx.referenced = nullptr;

  // Arguments in registers: rewrite the bodies (file assignment keeps using the original sizes, so the
  // partition does not depend on the option).
  std::vector<std::vector<std::string>> argsDeclarations(bodies.size());
  bool argsInRegisters = config().argsInRegisters;
  if (const char* env = std::getenv("REX_ARGS_IN_REGISTERS"))  // like REX_MAX_JUMP_TABLE_ENTRIES: per-run override
    argsInRegisters = std::atoi(env) != 0;
  if (argsInRegisters) {
    ArgsInRegistersOptions argsOpt;
    argsOpt.instrument = config().argsInRegistersInstrument;
    argsOpt.poison = config().argsInRegistersPoison;
    if (!config().argsInRegistersExcludeFile.empty()) {
      std::ifstream in(config().argsInRegistersExcludeFile);
      if (!in) {
        REXCODEGEN_ERROR("args_in_registers_exclude_file: cannot read {}", config().argsInRegistersExcludeFile);
        return false;
      }
      std::string line;
      while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
          line.pop_back();
        if (!line.empty())
          argsOpt.excluded.insert(line);
      }
    }
    ArgsInRegistersStats argsStats;
    try {
      ApplyArgsInRegisters(bodyNames, bodies, argsDeclarations, argsOpt, &argsStats);
    } catch (const std::exception& e) {
      REXCODEGEN_ERROR("{}", e.what());
      return false;
    }
    REXCODEGEN_INFO(
        "args_in_registers: {} functions, {} eligible ({} excluded), {} single-body, {} direct call sites passing {} "
        "arguments by value, {} calls keep the old ABI",
        argsStats.functions, argsStats.eligible, argsOpt.excluded.size(), argsStats.combined, argsStats.fastSites,
        argsStats.argsByValue, argsStats.unknownSites);
  }

  auto partition = OutputPartition::Load(outputPath / kPartitionFileName);
  auto buckets = partition.Assign(sizes, maxFileBytes);

  for (size_t index = 0; index < buckets.size(); ++index) {
    // Buckets are address-ordered, so a call can precede its definition.
    std::unordered_set<std::string> needed;
    for (size_t entry : buckets[index]) {
      needed.insert(references[entry].begin(), references[entry].end());
    }

    std::vector<std::string> ordered(needed.begin(), needed.end());
    std::sort(ordered.begin(), ordered.end());
    println("#pragma once\n");
    println("#include \"{}_pch.h\"\n", projectName);
    for (const auto& name : ordered) {
      println("DECLARE_REX_FUNC({});", name);
    }
    if (argsInRegisters) {
      if (config().argsInRegistersInstrument || config().argsInRegistersPoison) {
        println("#ifndef ME_ARGS_COUNT\n#define ME_ARGS_COUNT(name, kind) ((void)0)\n#endif");
        println("#ifndef ME_ARGS_POISON\n#define ME_ARGS_POISON(mask) ((void)0)\n#endif");
      }
      std::set<std::string> argsLines;
      for (size_t entry : buckets[index])
        argsLines.insert(argsDeclarations[entry].begin(), argsDeclarations[entry].end());
      for (const auto& line : argsLines)
        println("{}", line);
    }
    SaveCurrentOutData(fmt::format("{}_funcs.{}.h", projectName, index));

    println("#include \"{}_funcs.{}.h\"\n", projectName, index);
    for (size_t entry : buckets[index]) {
      out += bodies[entry];
    }
    SaveCurrentOutData(fmt::format("{}_recomp.{}.cpp", projectName, index));
  }

  out = partition.Serialize();
  SaveCurrentOutData(kPartitionFileName);

  REXCODEGEN_TRACE("Recompilation complete.");

  // Generate sources.cmake
  REXCODEGEN_TRACE("Recompile: generating sources.cmake");
  {
    auto& recompFiles = tmplData["recomp_files"];
    recompFiles = nlohmann::json::array();
    for (size_t i = 0; i < buckets.size(); ++i) {
      recompFiles.push_back(fmt::format("{}_recomp.{}.cpp", projectName, i));
    }
    out = renderWithJson(registry, "codegen/sources_cmake", tmplData);
    SaveCurrentOutData("sources.cmake");
  }

  // Write all buffered files to disk
  return FlushPendingWrites();
}

void CodegenWriter::SaveCurrentOutData(const std::string_view name) {
  if (!out.empty()) {
    pendingWrites.emplace_back(std::string(name), std::move(out));
    out.clear();
  }
}

bool CodegenWriter::FlushPendingWrites() {
  std::filesystem::path outputPath = ctx_.configDir() / config().outDirectoryPath;

  std::unordered_set<std::string> emitted;
  emitted.reserve(pendingWrites.size());

  // A swallowed failure would be stamped as success and skipped on the next run.
  bool ok = true;

  for (const auto& [filename, content] : pendingWrites) {
    emitted.insert(filename);
    auto filePath = outputPath / filename;

    switch (WriteIfChanged(filePath, content)) {
      case WriteOutcome::Failed:
        REXCODEGEN_ERROR("Failed to write {}", filePath.string());
        ok = false;
        break;
      case WriteOutcome::Unchanged:
        REXCODEGEN_TRACE("Unchanged, skipping write: {}", filePath.string());
        unchangedFiles_.push_back(filename);
        break;
      case WriteOutcome::Written:
        REXCODEGEN_TRACE("Wrote {} bytes to {}", content.size(), filePath.string());
        writtenFiles_.push_back(filename);
        break;
    }
  }

  for (const auto& entry : std::filesystem::directory_iterator(outputPath)) {
    if (!entry.is_regular_file())
      continue;
    auto filename = entry.path().filename().string();
    if (emitted.contains(filename))
      continue;
    if (!IsGeneratedOutputName(filename, config().projectName))
      continue;

    std::error_code ec;
    std::filesystem::remove(entry.path(), ec);
    if (ec) {
      REXCODEGEN_ERROR("Failed to delete stale output {}: {}", entry.path().string(), ec.message());
      continue;
    }
    REXCODEGEN_TRACE("Deleted stale output: {}", entry.path().string());
    deletedFiles_.push_back(filename);
  }

  pendingWrites.clear();
  return ok;
}

}  // namespace rex::codegen
