#include "app/clean_up.h"

#include "app/app.h"
#include "app/format.h"
#include "app/pages/settings/logic.h"
#include "widgets/dialog.h"
#include "widgets/toast.h"

namespace shard::ui::app {

namespace {

std::string clips(int count) { return std::to_string(count) + (count == 1 ? " clip" : " clips"); }

} // namespace

void askCleanUp(Rml::Element* owner, std::function<void(bool running, const std::string& error)> state)
{
  const policy::StorageStatus status = services().storage().status();
  confirm({.title = "Delete " + clips(status.reclaimCount) + "?",
           .text = "The " + settings::removal(status) + " will be deleted for good to get under the limit of " + bytesShort(status.limitBytes) +
                   ". Favorites, recordings and large videos are kept.",
           .confirm = "Delete clips",
           .danger = true,
           .owner = owner},
          [state = std::move(state), bytes = status.reclaimBytes](Answer answer) {
            if (answer != Answer::Confirm)
              return;
            state(true, "");
            services().storage().cleanUpNow(bytes, [state](const services::Result<int>& result) {
              if (result)
                toast(clips(result.value()) + " deleted", ToastKind::Ok);
              state(false, result ? "" : "Shard could not delete the clips. Try again.");
            });
          });
}

} // namespace shard::ui::app
