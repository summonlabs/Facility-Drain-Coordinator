// Facility Drain Coordinator — DCCP physical fleet lifecycle.
//
// Copyright 2026 Summon Software Labs.
// Apache License 2.0. No telemetry transmission.
//
// What supports a removal answer: evidence about this plan's world, taken after the
// last fence, that says how much remains and is still true.

#include "fdc_test_support.hpp"
#include "test_harness.hpp"

using namespace facilitydrain;
using fdc_test::Scaffold;
using fdc_test::generations;
using fdc_test::network_path;
using fdc_test::residual;
using fdc_test::workload;

namespace {

constexpr PlanId kPlan{901};
const DomainMask kAsiOnly = DomainMask::of(OwnerDomain::kAsi);

/// A plan that requires ASI alone, with a complete enumeration of its consumers.
Scaffold enumerated(const std::vector<ConsumerRecord>& consumers = {}) {
  Scaffold scaffold = Scaffold::ephemeral();
  scaffold.create_plan(kPlan, consumers, {DrainScope{ScopeKind::kRack, 9}}, kAsiOnly);
  scaffold.enumerate(kPlan, OwnerDomain::kAsi, CoverageState::kComplete, 1, consumers);
  return scaffold;
}

ErrorCode asi_code(Scaffold& scaffold) {
  return scaffold.evaluate(kPlan).domains[domain_index(OwnerDomain::kAsi)].blocking_code;
}

RecordEnumerationRequest enumeration_of(Scaffold& scaffold, OwnerDomain domain, std::uint64_t generation,
                                        std::vector<ConsumerRecord> consumers) {
  RecordEnumerationRequest request;
  request.context = scaffold.next(kPlan, scaffold.revision_of(kPlan));
  request.domain = domain;
  request.coverage = CoverageState::kComplete;
  request.generation = EvidenceGeneration{generation};
  request.observed_at = request.context.observation;
  request.scope_manifest_digest = scaffold.plan(kPlan).spec.targets.digest();
  request.consumers = std::move(consumers);
  request.generations = generations(1);
  request.source = "contract";
  return request;
}

void fence(Scaffold& scaffold) {
  FenceSafeToRemoveRequest request;
  request.context = scaffold.next(kPlan, scaffold.revision_of(kPlan));
  request.reason = FenceReason::kOperatorFence;
  request.detail = "contract";
  FDC_REQUIRE_OK(scaffold.coordinator().fence_safe_to_remove(request));
}

}  // namespace

FDC_TEST(contract_verdict, a_proven_scope_is_granted) {
  Scaffold scaffold = enumerated();
  scaffold.ingest(kPlan, OwnerDomain::kAsi, CompletionState::kDrained, 2, true, 0);
  FDC_CHECK(asi_code(scaffold) == ErrorCode::kOk);
  scaffold.grant(kPlan);
  FDC_CHECK(scaffold.plan(kPlan).grant_live);
}

FDC_TEST(contract_verdict, obligations_gone_before_the_report_do_not_answer_it) {
  Scaffold scaffold = enumerated({workload(1), workload(2)});
  scaffold.ingest(kPlan, OwnerDomain::kAsi, CompletionState::kDrainedWithResiduals, 2, true, 2,
                  {residual(OwnerDomain::kAsi, 1, ResidualKind::kObligationActive),
                   residual(OwnerDomain::kAsi, 2, ResidualKind::kObligationActive)});
  scaffold.resolve_residual(kPlan, OwnerDomain::kAsi, 1, ResidualKind::kObligationActive, 2);
  scaffold.resolve_residual(kPlan, OwnerDomain::kAsi, 2, ResidualKind::kObligationActive, 2);
  FDC_CHECK(asi_code(scaffold) == ErrorCode::kOk);

  // The owner counted again and still finds two, naming neither.
  scaffold.ingest(kPlan, OwnerDomain::kAsi, CompletionState::kDrainedWithResiduals, 3, true, 2);
  FDC_CHECK(asi_code(scaffold) == ErrorCode::kUnknownObligation);
  FDC_CHECK(scaffold.evaluate(kPlan).verdict == SafeToRemoveVerdict::kDenied);
  FDC_CHECK(scaffold.plan(kPlan).state != DrainState::kDrained);

  // Two that are named and relinquished after that report answer it.
  for (const std::uint64_t obligation : {3U, 4U}) {
    scaffold.record_residual(kPlan, residual(OwnerDomain::kAsi, obligation, ResidualKind::kObligationActive));
    scaffold.resolve_residual(kPlan, OwnerDomain::kAsi, obligation, ResidualKind::kObligationActive, 3);
  }
  FDC_CHECK(asi_code(scaffold) == ErrorCode::kOk);
}

FDC_TEST(contract_verdict, an_enumeration_of_another_generation_set_is_not_accepted) {
  // Recorded under another set.
  {
    Scaffold scaffold = Scaffold::ephemeral();
    scaffold.create_plan(kPlan, {}, {DrainScope{ScopeKind::kRack, 9}}, kAsiOnly);
    const RecordEnumerationOutcome recorded =
        scaffold.enumerate(kPlan, OwnerDomain::kAsi, CoverageState::kComplete, 1, {}, generations(500));
    FDC_CHECK(!recorded.accepted);
    scaffold.ingest(kPlan, OwnerDomain::kAsi, CompletionState::kDrained, 2, true, 0);
    FDC_CHECK(asi_code(scaffold) == ErrorCode::kGenerationIncompatible);
    FDC_CHECK(scaffold.plan(kPlan).enumerations[0].present);
    FDC_CHECK(scaffold.plan(kPlan).enumerations[0].rejection == ErrorCode::kGenerationIncompatible);
    IssueRequestsRequest issue;
    issue.context = scaffold.next(kPlan, scaffold.revision_of(kPlan));
    issue.domains = kAsiOnly;
    FDC_CHECK_CODE(scaffold.coordinator().issue_requests(issue), ErrorCode::kGenerationIncompatible);
  }
  // The plan moved to another set, and only the completion was reported again.
  {
    Scaffold scaffold = enumerated();
    RevisePlanRequest revise;
    revise.context = scaffold.next(kPlan, scaffold.revision_of(kPlan));
    revise.generations = generations(500);
    revise.reason = FenceReason::kPlanRevised;
    FDC_REQUIRE_OK(scaffold.coordinator().revise_plan(revise));
    scaffold.ingest(kPlan, OwnerDomain::kAsi, CompletionState::kDrained, 2, true, 0, {}, generations(500));
    FDC_CHECK(asi_code(scaffold) == ErrorCode::kGenerationIncompatible);
    scaffold.enumerate(kPlan, OwnerDomain::kAsi, CoverageState::kComplete, 3, {}, generations(500));
    FDC_CHECK(asi_code(scaffold) == ErrorCode::kOk);
  }
}

FDC_TEST(contract_verdict, only_an_enumeration_of_this_world_binds_a_manifest) {
  Scaffold scaffold = Scaffold::ephemeral();
  scaffold.create_plan(kPlan, {}, {DrainScope{ScopeKind::kRack, 9}}, kAsiOnly, generations(1), false);
  const RecordEnumerationOutcome foreign =
      scaffold.enumerate(kPlan, OwnerDomain::kAsi, CoverageState::kComplete, 1, {workload(1)}, generations(500));
  FDC_CHECK(!foreign.bound_manifest);
  FDC_CHECK(!foreign.accepted);
  FDC_CHECK(!scaffold.plan(kPlan).spec.bindings.manifest_digest(OwnerDomain::kAsi).has_value());
  const RecordEnumerationOutcome own =
      scaffold.enumerate(kPlan, OwnerDomain::kAsi, CoverageState::kComplete, 2, {workload(2)});
  FDC_CHECK(own.bound_manifest);
  FDC_CHECK(own.accepted);
}

FDC_TEST(contract_verdict, an_enumeration_before_the_floor_is_not_accepted) {
  Scaffold scaffold = enumerated();
  fence(scaffold);
  RecordEnumerationRequest old = enumeration_of(scaffold, OwnerDomain::kAsi, 2, {});
  old.observed_at = scaffold.plan(kPlan).fence->floor;
  auto recorded = scaffold.coordinator().record_enumeration(old);
  FDC_REQUIRE_OK(recorded);
  FDC_CHECK(!recorded.value().accepted);
}

FDC_TEST(contract_verdict, an_enumeration_never_loses_an_obligation_it_named) {
  Scaffold scaffold = enumerated();
  auto mixed = scaffold.coordinator().record_enumeration(
      enumeration_of(scaffold, OwnerDomain::kAsi, 2, {network_path(77)}));
  FDC_CHECK_CODE(mixed, ErrorCode::kConflictingField);
  FDC_CHECK(scaffold.plan(kPlan).enumerations[0].evidence.generation == EvidenceGeneration{1});
}

FDC_TEST(contract_verdict, a_fence_passes_everything_the_plan_has_recorded) {
  // The owner's own numbering is far ahead of the caller's.
  Scaffold scaffold = Scaffold::ephemeral();
  scaffold.create_plan(kPlan, {}, {DrainScope{ScopeKind::kRack, 9}}, kAsiOnly);
  RecordEnumerationRequest enumeration = enumeration_of(scaffold, OwnerDomain::kAsi, 1, {});
  enumeration.observed_at = ObservationSequence{5000};
  FDC_REQUIRE_OK(scaffold.coordinator().record_enumeration(enumeration));
  IngestCompletionRequest completion;
  completion.context = scaffold.next(kPlan, scaffold.revision_of(kPlan));
  completion.domain = OwnerDomain::kAsi;
  completion.state = CompletionState::kDrained;
  completion.generation = EvidenceGeneration{2};
  completion.observed_at = ObservationSequence{5001};
  completion.payload_digest = digest_text("report");
  completion.manifest_digest = consumer_manifest_digest(OwnerDomain::kAsi, {});
  completion.scope_manifest_digest = scaffold.plan(kPlan).spec.targets.digest();
  completion.generations = generations(1);
  completion.residual_count_known = true;
  completion.source = "contract";
  FDC_REQUIRE_OK(scaffold.coordinator().ingest_completion(completion));
  FDC_CHECK(asi_code(scaffold) == ErrorCode::kOk);

  fence(scaffold);
  FDC_CHECK(scaffold.plan(kPlan).fence->floor == ObservationSequence{5001});
  FDC_CHECK(asi_code(scaffold) == ErrorCode::kStaleEvidence);
  FDC_CHECK(scaffold.evaluate(kPlan).verdict == SafeToRemoveVerdict::kDenied);
}
