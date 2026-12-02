# The ISO images this flake builds, as packages.<system>.iso-<name>; `iso` is
# iso-live. Each image is a Runix system: `modules` say what is in it, and
# `iso` sets runix.iso (firmware, compression, boot timeout, volume label...).
#
# fileName fields: {name} {version} {date} {time} {rev} {system}. The date,
# time and rev are the commit's, so the same commit names its ISO the same.
{ blxshell }:
{
  version = "unstable";
  fileName = "runix-{name}-{date}-{system}.iso";

  images = {
    # The console installer: small, and works on any machine.
    live = {
      modules = [ ];
    };

    # The console installer and nothing more: firmware only for network
    # cards and AMD and Intel graphics, so the smallest image. Machines whose
    # Wi-Fi it misses can install over a cable or use `live`.
    minimal = {
      modules = [ ];
      iso.firmware = "installer";
    };

    # blxshell on zwwm, signed in at boot, with the installer one click away.
    desktop = {
      modules = [
        blxshell.runixModules.default
        ./profiles/live-desktop.nix
      ];
      iso = {
        volumeId = "RUNIX_DESKTOP";
        timeout = 5;
      };
    };
  };
}
