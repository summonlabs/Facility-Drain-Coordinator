// Facility Drain Coordinator — DCCP physical fleet lifecycle.
//
// Copyright 2026 Summon Software Labs.
// Apache License 2.0. No telemetry transmission.
//
// The residual ledger and the requests: nothing recorded is lost, and nothing is
// relinquished that may not be.

#include "fdc_test_support.hpp"
#include "test_harness.hpp"

using namespace facilitydrain;
using fdc_test::Scaffold;
using fdc_test::TempDir;
using fdc_test::generations;
using fdc_test::residual;
using fdc_test::workload;

namespace {

constexpr PlanId kPlan{902};
const DomainMask kAsiOnly = DomainMask::of(OwnerDomain::kAsi);

IngestCompletionRequest report(Scaffold& scaffold, std::uint64_t generation, std::uint64_t count,
                               std::vector<ResidualEntry> residuals) {
  IngestCompletionRequest request;
  request.context = scaffold.next(kPlan, scaffold.revision_of(kPlan));
  request.domain = OwnerDomain::kAsi;
  request.state = count == 0 ? CompletionState::kDrained : CompletionState::kDrainedWithResiduals;
  request.generation = EvidenceGeneration{generation};
  request.observed_at = request.context.observation;
  request.payload_digest = digest_text("report");
  request.manifest_digest = scaffold.plan(kPlan).spec.bindings.manifest_digest(OwnerDomain::kAsi).value();
  request.scope_manifest_digest = scaffold.plan(kPlan).spec.targets.digest();
  request.generations = generations(1);
  request.residual_count_known = true;
  request.residual_count = count;
  request.residuals = std::move(residuals);
  request.source = "contract";
  return request;
}

ResolveResidualRequest resolution(Scaffold& scaffold, ResidualKind kind, std::uint64_t obligation) {
  ResolveResidualRequest request;
  request.context = scaffold.next(kPlan, scaffold.revision_of(kPlan));
  request.obligation = ObligationId{obligation};
  request.domain = OwnerDomain::kAsi;
  request.kind = kind;
  request.resolution_evidence_generation = EvidenceGeneration{1};
  return request;
}

/// A plan with one consumer, enumerated, whose request is staged.
Scaffold requested(Scaffold scaffold) {
  scaffold.create_plan(kPlan, {workload(1)}, {DrainScope{ScopeKind::kRack, 9}}, kAsiOnly);
  scaffold.enumerate(kPlan, OwnerDomain::kAsi, CoverageState::kComplete, 1, {workload(1)});
  scaffold.issue(kPlan, kAsiOnly);
  return scaffold;
}

}  // namespace

FDC_TEST(contract_ledger, a_reported_residual_is_recorded_and_relinquished) {
  Scaffold scaffold = requested(Scaffold::ephemeral());
  FDC_REQUIRE_OK(scaffold.coordinator().ingest_completion(
      report(scaffold, 2, 1, {residual(OwnerDomain::kAsi, 1, ResidualKind::kObligationActive)})));
  FDC_CHECK_EQ(scaffold.plan(kPlan).residuals.open_count(), 1U);
  FDC_REQUIRE_OK(scaffold.coordinator().resolve_residual(resolution(scaffold, ResidualKind::kObligationActive, 1)));
  FDC_CHECK_EQ(scaffold.plan(kPlan).residuals.open_count(), 0U);
}

FDC_TEST(contract_ledger, a_report_never_pushes_an_open_obligation_out) {
  Limits limits;
  limits.max_residuals_per_plan = 2;
  Scaffold scaffold = requested(Scaffold::ephemeral(limits));
  scaffold.record_residual(kPlan, residual(OwnerDomain::kAsi, 1, ResidualKind::kObligationActive));
  auto too_many = scaffold.coordinator().ingest_completion(
      report(scaffold, 2, 2, {residual(OwnerDomain::kAsi, 2, ResidualKind::kObligationActive),
                              residual(OwnerDomain::kAsi, 3, ResidualKind::kObligationActive)}));
  FDC_CHECK_CODE(too_many, ErrorCode::kTooManyEntries);
  FDC_CHECK_EQ(scaffold.plan(kPlan).residuals.entries.size(), std::size_t{1});
  FDC_CHECK_EQ(scaffold.plan(kPlan).residuals.entries.front().obligation, ObligationId{1});
  // One it already holds, and one more, still fit.
  FDC_REQUIRE_OK(scaffold.coordinator().ingest_completion(
      report(scaffold, 2, 2, {residual(OwnerDomain::kAsi, 1, ResidualKind::kObligationActive),
                              residual(OwnerDomain::kAsi, 3, ResidualKind::kObligationActive)})));
  FDC_CHECK_EQ(scaffold.plan(kPlan).residuals.entries.size(), std::size_t{2});
}

FDC_TEST(contract_ledger, a_report_cannot_mark_its_own_residuals_resolved) {
  Scaffold scaffold = requested(Scaffold::ephemeral());
  ResidualEntry claimed = residual(OwnerDomain::kAsi, 1, ResidualKind::kObligationActive);
  claimed.resolved_at = ObservationSequence{3};
  claimed.resolution_evidence_generation = EvidenceGeneration{9};
  FDC_REQUIRE_OK(scaffold.coordinator().ingest_completion(report(scaffold, 2, 1, {claimed})));
  const ResidualEntry recorded = scaffold.plan(kPlan).residuals.entries.front();
  FDC_CHECK(recorded.resolved_at.is_default());
  FDC_CHECK(recorded.resolution_evidence_generation.is_default());

  ResidualEntry unknown = residual(OwnerDomain::kAsi, 2, static_cast<ResidualKind>(99));
  FDC_CHECK_CODE(scaffold.coordinator().ingest_completion(report(scaffold, 3, 1, {unknown})),
                 ErrorCode::kInvalidEnumValue);
}

FDC_TEST(contract_ledger, a_protected_obligation_is_not_relinquished) {
  Scaffold scaffold = requested(Scaffold::ephemeral());
  scaffold.record_residual(kPlan, residual(OwnerDomain::kAsi, 1, ResidualKind::kProtectedObligation));
  FDC_CHECK_CODE(scaffold.coordinator().resolve_residual(resolution(scaffold, ResidualKind::kProtectedObligation, 1)),
                 ErrorCode::kProtectedObligation);
  FDC_CHECK_EQ(scaffold.plan(kPlan).residuals.open_count(), 1U);
}

FDC_TEST(contract_ledger, an_obligation_that_came_back_needs_fresh_evidence) {
  for (const bool in_a_report : {false, true}) {
    Scaffold scaffold = requested(Scaffold::ephemeral());
    scaffold.record_residual(kPlan, residual(OwnerDomain::kAsi, 1, ResidualKind::kObligationActive));
    FDC_REQUIRE_OK(
        scaffold.coordinator().resolve_residual(resolution(scaffold, ResidualKind::kObligationActive, 1)));
    if (in_a_report) {
      auto reported = scaffold.coordinator().ingest_completion(
          report(scaffold, 2, 1, {residual(OwnerDomain::kAsi, 1, ResidualKind::kObligationActive)}));
      FDC_REQUIRE_OK(reported);
      FDC_CHECK(reported.value().fenced);
      FDC_CHECK(reported.value().fence.has_value());
    } else {
      scaffold.ingest(kPlan, OwnerDomain::kAsi, CompletionState::kDrained, 2, true, 0);
      const RecordResidualOutcome reopened =
          scaffold.record_residual(kPlan, residual(OwnerDomain::kAsi, 1, ResidualKind::kObligationActive));
      FDC_CHECK(reopened.fenced);
      FDC_CHECK(reopened.fence.has_value());
    }
    // Nobody had an answer yet, and what was reported before cannot give one now.
    FDC_REQUIRE(scaffold.plan(kPlan).fence.has_value());
    FDC_CHECK(scaffold.plan(kPlan).fence->reason == FenceReason::kNewObligation);
    FDC_REQUIRE_OK(
        scaffold.coordinator().resolve_residual(resolution(scaffold, ResidualKind::kObligationActive, 1)));
    FDC_CHECK(scaffold.evaluate(kPlan).verdict == SafeToRemoveVerdict::kDenied);
    FDC_CHECK(scaffold.evaluate(kPlan).primary_blocking_code == ErrorCode::kStaleEvidence);
  }
}

FDC_TEST(contract_ledger, the_longest_accepted_reason_ends_a_plan) {
  const std::string longest(Limits{}.max_annotation_bytes, 'r');
  for (const bool cancel : {true, false}) {
    TempDir dir{"contract-reason"};
    Scaffold scaffold = requested(Scaffold::durable(dir.path()));
    if (cancel) {
      CancelPlanRequest request;
      request.context = scaffold.next(kPlan, scaffold.revision_of(kPlan));
      request.reason = longest;
      FDC_REQUIRE_OK(scaffold.coordinator().cancel_plan(request));
    } else {
      FailPlanRequest request;
      request.context = scaffold.next(kPlan, scaffold.revision_of(kPlan));
      request.reason = longest;
      FDC_REQUIRE_OK(scaffold.coordinator().fail_plan(request));
    }
    FDC_CHECK_EQ(scaffold.plan(kPlan).requests.front().settlement_detail, longest);
  }
}

FDC_TEST(contract_ledger, requests_keep_their_bounds) {
  Limits limits;
  limits.max_requests_per_plan = 1;
  Scaffold scaffold = requested(Scaffold::ephemeral(limits));
  const DrainRequestId staged = scaffold.plan(kPlan).requests.front().id;
  SupersedeRequestRequest supersede;
  supersede.context = scaffold.next(kPlan, scaffold.revision_of(kPlan));
  supersede.request = staged;
  supersede.reason = "contract";
  FDC_CHECK_CODE(scaffold.coordinator().supersede_request(supersede), ErrorCode::kTooManyEntries);

  ConfirmDeliveryRequest delivery;
  delivery.context = scaffold.next(kPlan, scaffold.revision_of(kPlan));
  delivery.request = staged;
  delivery.delivery_reference = std::string("two\nlines");
  FDC_CHECK_CODE(scaffold.coordinator().confirm_delivery(delivery), ErrorCode::kInvalidText);
  FDC_CHECK(scaffold.plan(kPlan).requests.front().state == RequestState::kStaged);
}
