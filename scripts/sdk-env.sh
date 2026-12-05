# Source from a script whose working directory is the Xenia repository.
SDK="${MPC_SDK:-$PWD/vendor/mpc-plugin-builder-sdk}"
if [ ! -f "$SDK/framework/mpc_plugin.h" ] || [ ! -f "$SDK/VERSION" ] ||
   [ "$(tr -d '\r\n' < "$SDK/VERSION")" != 1.1 ]; then
  echo "MPC Plugin SDK 1.1 required: $SDK (override with MPC_SDK)" >&2
  exit 1
fi
SDK="$(cd -- "$SDK" && pwd)"
