// Facility Drain Coordinator — DCCP physical fleet lifecycle.
//
// Copyright 2026 Summon Software Labs.
// Apache License 2.0. No telemetry transmission.
//
// The durable store: a mutation that was refused did not happen, for the next open
// either, and a reader sees one whole generation whatever the writer is doing.

#include "fdc_test_support.hpp"
#include "test_harness.hpp"

#include "facilitydrain/version.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace facilitydrain;
using fdc_test::Scaffold;
using fdc_test::TempDir;
using fdc_test::workload;

namespace {

constexpr PlanId kPlan{903};

Result<RevisePlanOutcome> revise(Scaffold& scaffold, const char* detail) {
  RevisePlanRequest request;
  request.context = scaffold.next(kPlan, scaffold.revision_of(kPlan));
  request.reason = FenceReason::kPlanRevised;
  request.detail = detail;
  return scaffold.coordinator().revise_plan(request);
}

Result<Coordinator> open_reader(const std::filesystem::path& root) {
  CoordinatorOpenRequest request;
  request.root = root;
  request.read_only = true;
  request.create_if_missing = false;
  return Coordinator::open(request);
}

}  // namespace

FDC_TEST(contract_store, a_published_plan_survives_a_restart) {
  TempDir dir{"contract-plain"};
  {
    Scaffold scaffold = Scaffold::durable(dir.path());
    scaffold.create_plan(kPlan);
    FDC_REQUIRE_OK(revise(scaffold, "once"));
  }
  Scaffold again = Scaffold::durable(dir.path());
  FDC_CHECK_EQ(again.revision_of(kPlan), Revision{2});
}

FDC_TEST(contract_store, a_publish_that_fails_at_the_pointer_leaves_a_store_that_opens) {
  for (const FaultPoint point : {FaultPoint::kAfterPointerBeforeFlush, FaultPoint::kAfterPointerFlush}) {
    for (const bool first_publish : {false, true}) {
      TempDir dir{"contract-pointer"};
      if (!first_publish) {
        Scaffold seed = Scaffold::durable(dir.path());
        seed.create_plan(kPlan);
      }
      PublishFaultHooks faults;
      faults.fail_at = point;
      {
        Scaffold scaffold = Scaffold::durable(dir.path(), Limits{}, faults);
        for (int attempt = 0; attempt < 2; ++attempt) {
          if (first_publish) {
            CreatePlanRequest create;
            create.context = scaffold.next(kPlan, Revision{1});
            create.id = kPlan;
            create.scope = DrainScope{ScopeKind::kRack, 9};
            create.targets = {create.scope};
            create.declared_required_domains = DomainMask::of(OwnerDomain::kAsi);
            create.generations = fdc_test::generations(1);
            create.policy_id = PolicyId{7};
            create.policy_digest = digest_text("policy");
            FDC_CHECK_CODE(scaffold.coordinator().create_plan(create), ErrorCode::kCommitFailed);
          } else {
            FDC_CHECK_CODE(revise(scaffold, "refused"), ErrorCode::kCommitFailed);
          }
        }
      }
      CoordinatorOpenRequest request;
      request.root = dir.path();
      auto reopened = Coordinator::open(request);
      FDC_REQUIRE_OK(reopened);
      // What was refused did not happen.
      FDC_CHECK_EQ(reopened.value().commit_sequence(), CommitSequence{first_publish ? 0U : 1U});
      if (!first_publish) {
        FDC_CHECK_EQ(reopened.value().plan(kPlan).value().spec.revision, Revision{1});
      }
    }
  }
}

FDC_TEST(contract_store, a_folder_with_a_transient_name_is_not_one_of_its_files) {
  TempDir dir{"contract-folder"};
  std::filesystem::create_directory(dir.path() / "tmp-notes");
  {
    Scaffold scaffold = Scaffold::durable(dir.path());
    scaffold.create_plan(kPlan);
  }
  const auto inspection = inspect_store(dir.path(), Limits{});
  FDC_REQUIRE_OK(inspection);
  FDC_CHECK_EQ(inspection.value().transient_files, std::uint64_t{0});
  FDC_CHECK(std::filesystem::is_directory(dir.path() / "tmp-notes"));
}

FDC_TEST(contract_store, a_reader_beside_a_writer_sees_one_generation) {
  TempDir dir{"contract-readers"};
  Scaffold scaffold = Scaffold::durable(dir.path());
  scaffold.create_plan(kPlan);
  // A state of some size, so that a reader needs its time.
  for (std::uint64_t number = 0; number < 40U; ++number) {
    scaffold.create_plan(PlanId{2000U + number}, {workload(number + 1U)});
  }
  std::atomic<std::uint64_t> published{scaffold.coordinator().commit_sequence().value()};
  std::atomic<bool> stop{false};
  std::atomic<int> refused{0};
  std::atomic<int> went_back{0};
  const auto read = [&] {
    while (!stop.load()) {
      const std::uint64_t floor = published.load();
      const auto reader = open_reader(dir.path());
      const auto inspection = inspect_store(dir.path(), Limits{});
      if (!reader || !inspection) {
        refused.fetch_add(1);
        continue;
      }
      if (reader.value().commit_sequence().value() < floor || inspection.value().sequence.value() < floor) {
        went_back.fetch_add(1);
      }
    }
  };
  std::vector<std::thread> readers;
  for (int index = 0; index < 3; ++index) {
    readers.emplace_back(read);
  }
  bool written = true;
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds{4};
  for (int round = 0; round < 400 && written && std::chrono::steady_clock::now() < end; ++round) {
    written = revise(scaffold, "next").has_value();
    published.store(scaffold.coordinator().commit_sequence().value());
  }
  stop.store(true);
  for (std::thread& reader : readers) {
    reader.join();
  }
  FDC_CHECK(written);
  FDC_CHECK_EQ(refused.load(), 0);
  FDC_CHECK_EQ(went_back.load(), 0);
}

FDC_TEST(contract_store, a_generation_nobody_published_is_still_refused) {
  TempDir dir{"contract-unpublished"};
  {
    Scaffold scaffold = Scaffold::durable(dir.path());
    scaffold.create_plan(kPlan);
  }
  std::filesystem::copy_file(dir.path() / "gen-00000000000000000001.fdcdrain",
                             dir.path() / "gen-00000000000000000002.fdcdrain");
  FDC_CHECK_CODE(open_reader(dir.path()), ErrorCode::kStoreRecoveryFailed);
}
