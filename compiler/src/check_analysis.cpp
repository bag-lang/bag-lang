// Analysis-mode item-by-item checker driver (split from checker.cpp in A3.5).
// Drives the authoritative static checker via the narrow CheckerSession facade,
// attaching AnalysisDataObserver and CheckRecovery without accessing Checker's
// private state or duplicating language rules.
#include "checker.hpp"

#include <vector>

#include "check_observer.hpp"
#include "checker_internal.hpp"
#include "ownership.hpp"

namespace bag {

CheckAnalysisResult check_for_analysis(const Program &program, TypeTable *types, const CheckAnalysisOptions &opts) {
    TypeTable local;
    TypeTable &table = types ? *types : local;

    CheckAnalysisResult res;
    AnalysisDataObserver observer(res.analysis);
    CheckRecovery recovery;
    CheckerSession session(program, &table, &observer, &recovery);
    session.register_builtins();

    auto record_err = [&](const Diagnostic &d) {
        if (!res.first_error) res.first_error = d;
        res.check_diagnostics.push_back(d);
    };

    for (const auto &[kind, i] : program.order) {
        if (const auto err = session.register_item(kind, i)) {
            record_err(*err);
            if (!opts.continue_across_functions) return res;
        }
    }

    for (const ErrorDecl &d : program.errors) {
        if (const auto err = session.check_error_decl(d)) {
            record_err(*err);
            if (!opts.continue_across_functions) return res;
        }
    }
    for (const EnumDecl &d : program.enums) {
        if (const auto err = session.check_enum_decl(d)) {
            record_err(*err);
            if (!opts.continue_across_functions) return res;
        }
    }
    bool structs_valid = true;
    for (const StructDecl &d : program.structs) {
        if (const auto err = session.check_struct_decl(d)) {
            structs_valid = false;
            record_err(*err);
            if (!opts.continue_across_functions) return res;
        }
    }
    if (structs_valid) {
        for (const StructDecl &d : program.structs) {
            if (const auto err = session.check_struct_size(d)) {
                record_err(*err);
                if (!opts.continue_across_functions) return res;
                break;
            }
        }
        for (const StructDecl &d : program.structs) {
            if (const auto err = session.check_extern_struct(d)) {
                record_err(*err);
                if (!opts.continue_across_functions) return res;
            }
        }
    }
    res.struct_sizes = session.struct_sizes();

    std::vector<const Function *> clean_functions;
    for (const Function &f : program.functions) {
        if (const auto err = session.check_function(f)) {
            record_err(*err);
            if (!opts.continue_across_functions) return res;
        } else {
            clean_functions.push_back(&f);
        }
    }

    if (opts.require_main) {
        if (const auto err = session.check_main()) {
            record_err(*err);
            if (!opts.continue_across_functions) return res;
        }
    }

    for (const Function *f : clean_functions) {
        if (const auto own_err = check_function_ownership(*f, table)) {
            if (!res.first_error) res.first_error = *own_err;
            res.ownership_diagnostics.push_back(*own_err);
            if (!opts.continue_across_functions) return res;
        }
    }
    return res;
}

}  // namespace bag
