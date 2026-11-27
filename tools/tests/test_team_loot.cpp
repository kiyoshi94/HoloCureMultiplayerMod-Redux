#include "../../HolocureMultiplayerMod/HolocureMultiplayerMod/source/TeamLootModel.h"
#include <array>
#include <iostream>
#include <stdexcept>

void check(bool value, const char* reason) { if (!value) throw std::runtime_error(reason); }
int main() {
    using namespace TeamLoot;
    Model::Router router;
    router.Reset(1);
    const std::array<std::uint32_t, 3> players{0,1,2};
    check(router.SetMembers(players), "party rejected");
    auto box = router.Claim(Kind::Box,10,0);
    check(box && box->recipient == 0 && box->revision == 0, "box did not initially belong to its opener");
    check(!router.Transfer(0,1,box->id,0,1), "unopened reward was transferred");
    check(router.Offer(box->id,3), "three-item box rejected");
    check(!router.Transfer(99,1,box->id,0,1), "unknown sender accepted");
    check(!router.Transfer(0,1,box->id,0,99), "unknown recipient accepted");
    check(!router.Transfer(2,1,box->id,0,1), "non-owner transferred a box");
    check(!router.Transfer(0,1,box->id,0,0), "self transfer accepted");
    check(!router.Transfer(0,2,box->id,0,1), "wrong run accepted");
    check(!router.Transfer(0,1,box->id+1,0,1), "wrong ticket accepted");
    auto moved = router.Transfer(0,1,box->id,0,1);
    check(moved && moved->opener == 0 && moved->recipient == 1 && moved->revision == 1 &&
        moved->id == box->id && moved->world_instance == box->world_instance, "transfer changed interaction identity");
    check(router.Current()->reward_count == 3 && router.Current()->consumed_mask == 0, "transfer changed the offer");
    check(!router.Transfer(0,1,box->id,0,2), "duplicate transfer accepted");
    check(!router.Transfer(1,1,box->id,1,0), "passed reward could be passed back");
    check(!router.Take(0,1,box->id,0), "opener stole recipient reward");
    for (unsigned i=0;i<3;++i) {
        check(router.Take(1,1,box->id,i), "recipient reward rejected");
        check(!router.Take(1,1,box->id,i), "duplicate reward accepted");
    }
    check(!router.Complete(box->id,true), "spent box could be reopened");
    check(router.Complete(box->id), "interaction failed to close");
    check(!router.Claim(Kind::Box,10,0), "consumed world object accepted again");
    auto partial = router.Claim(Kind::Box,11,0);
    check(partial && router.Offer(partial->id,3) && router.Take(0,1,partial->id,0), "partial box setup failed");
    check(!router.Transfer(0,1,partial->id,0,1), "partly taken reward was transferred");
    check(router.Complete(partial->id), "partial box could not finish");
    auto old = box->id;
    router.Reset(2); check(router.SetMembers(players), "next party rejected");
    check(!router.Take(1,1,old,0), "old run reward accepted");
    auto stamp = router.Claim(Kind::Stamp,19,1);
    check(stamp && router.Offer(stamp->id,1) && router.Transfer(1,2,stamp->id,0,0) &&
        router.Take(0,2,stamp->id,0) && router.Complete(stamp->id), "stamp handoff failed");
    // One world anvil can grant several distinct, single-choice interactions.
    std::uint64_t previous = 0;
    for (unsigned remaining = 3; remaining != 0; --remaining) {
        auto anvil = router.Claim(Kind::Anvil,20,0);
        check(anvil && anvil->id != previous, "remaining anvil use rejected");
        check(router.Offer(anvil->id,1), "reopened anvil offer rejected");
        check(!router.Take(0,2,previous,0), "earlier use was accepted after reopening");
        check(router.Take(0,2,anvil->id,0), "anvil use rejected");
        check(router.Complete(anvil->id,remaining > 1), "anvil did not finish");
        previous = anvil->id;
    }
    check(!router.Claim(Kind::Anvil,20,0), "exhausted anvil was reopened");
    auto golden = router.Claim(Kind::GoldenAnvil,21,1);
    check(golden && router.Offer(golden->id,1) && router.Complete(golden->id,true), "cancelled golden anvil did not finish");
    golden = router.Claim(Kind::GoldenAnvil,21,1);
    check(golden && router.Offer(golden->id,1) && router.Take(1,2,golden->id,0) && router.Complete(golden->id),
        "golden anvil could not be used after cancellation");
    check(!router.Claim(Kind::GoldenAnvil,21,1), "spent golden anvil was reopened");
    // Bounded replay history must not impose a lifetime pickup cap in Endless.
    for (std::size_t i=0;i<Model::InteractionCap*3;++i) {
        auto use=router.Claim(Kind::Anvil,static_cast<std::int32_t>(100+i),0);
        check(use.has_value(), "long run exhausted loot history");
        check(router.Offer(use->id,1) && router.Take(0,2,use->id,0) && router.Complete(use->id), "normal anvil use failed");
    }
    const auto count=router.ClaimedCount();
    auto reserved=router.Claim(Kind::Box,99999,0);
    check(reserved.has_value() && router.CancelBeforeOffer(reserved->id), "reservation cancellation failed");
    check(router.ClaimedCount()==count && router.Claim(Kind::Box,99999,0).has_value(), "cancel did not restore bounded history");
    std::cout << "PASS: in-menu handoff, ownership, duplicate and stale rejection, long-run loot and cancellation\n";
}
