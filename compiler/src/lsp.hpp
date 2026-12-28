// Bag-Lang Language Server Protocol (LSP) stdio server.
//
// Shares the authoritative in-process compiler analysis engine (bag::analyze,
// bag::query_definition_lsp, bag::query_hover_lsp, bag::ComposedContext) with
// the CLI intelligence commands so CLI and LSP results are guaranteed to agree.
#pragma once

#include <string>
#include <vector>

namespace bag {

struct LspOptions {
    std::string manifest_path;  // Empty or "auto" for automatic discovery
    std::string target_name;
    std::string profile_override;
    std::vector<std::string> allow_services;
    std::vector<std::string> module_path;
};

// Runs the JSON-RPC 2.0 LSP loop over stdin/stdout until 'exit' or EOF.
int run_lsp_server(const LspOptions &opts);

// Converts between filesystem paths and file:// URIs.
std::string path_to_file_uri(const std::string &path);
std::string file_uri_to_path(const std::string &uri);

}  // namespace bag
