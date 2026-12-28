// Narrow observer interface through which the authoritative static checker
// reports resolved bindings, unresolved names, and local declarations to
// analysis consumers without introducing a second resolver (ADR-0029, A3.3).
//
// Ordinary compilation passes a null observer pointer, incurring zero virtual
// dispatch on the compilation path.
#pragma once

#include <optional>
#include <string_view>
#include <utility>

#include "ast.hpp"
#include "checker.hpp"
#include "diag.hpp"

namespace bag {

class CheckObserver {
public:
    virtual ~CheckObserver() = default;

    // Called at the authoritative resolution site when a name resolves to a declaration.
    // All string_view and AST pointers are borrowed from the Program being checked.
    virtual void on_binding(std::string_view name, std::string_view container, const char *kind,
                            const Span &reference, const Span &declaration, const Type &type) = 0;

    // Called at the authoritative resolution site when a name fails to resolve.
    virtual void on_unresolved(std::string_view name, const char *kind, const Span &reference,
                               const Type &type) = 0;

    // Called when a local variable, loop variable, or error binding is declared.
    virtual void on_local(std::string_view name, const char *kind, const Span &name_span,
                          const Span &full_span, const Type &type, bool is_mut,
                          const Function *owner) = 0;
};

// Standard analysis observer that records checker observations into AnalysisData.
class AnalysisDataObserver final : public CheckObserver {
public:
    explicit AnalysisDataObserver(AnalysisData &out) : out_(out) {}

    void on_binding(std::string_view name, std::string_view container, const char *kind,
                    const Span &reference, const Span &declaration, const Type &type) override {
        out_.bindings.push_back(AnalysisBinding{name, container, kind, reference, declaration, type, true});
    }

    void on_unresolved(std::string_view name, const char *kind, const Span &reference,
                       const Type &type) override {
        out_.bindings.push_back(AnalysisBinding{name, {}, kind, reference, Span{}, type, false});
    }

    void on_local(std::string_view name, const char *kind, const Span &name_span,
                  const Span &full_span, const Type &type, bool is_mut,
                  const Function *owner) override {
        out_.locals.push_back(AnalysisLocal{name, kind, name_span, full_span, type, is_mut, owner});
    }

private:
    AnalysisData &out_;
};

// Editor/analysis-only recovery state isolated from Checker (ADR-0029, A3.4).
// Ordinary compilation passes a null CheckRecovery pointer so first-error
// termination is preserved without allocating or touching recovery state.
class CheckRecovery {
public:
    // Keeps only the first diagnostic recorded for the current item; subsequent
    // errors in the same item are dropped to avoid reporting cascades.
    void record(const Diagnostic &diag) {
        if (!pending_) pending_ = diag;
    }

    // Consumes and clears the deferred first error for the current item, if any.
    [[nodiscard]] std::optional<Diagnostic> take() {
        std::optional<Diagnostic> out = std::move(pending_);
        pending_.reset();
        return out;
    }

    [[nodiscard]] bool has_pending() const { return pending_.has_value(); }

private:
    std::optional<Diagnostic> pending_;
};

}  // namespace bag
