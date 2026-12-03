# runix.deviceManager picks what handles device events: mdevd (small, the
# default) or udevd (eudev), for programs that need real udev, such as
# NetworkManager. The initrd uses mdevd either way.
{
  config,
  lib,
  pkgs,
  ...
}:
let
  cfg = config.services.udevd;

  # libinput, pipewire and the rest are built with libudev-zero, which hears
  # about devices on netlink group 4: mdevd sends there with -O 4, and under
  # udevd this helper does, after the rules have run.
  zeroHelper = pkgs.runCommandCC "libudev-zero-helper" { } ''
    mkdir -p "$out/bin"
    $CC -O2 -o "$out/bin/libudev-zero-helper" ${pkgs.libudev-zero.src}/contrib/helper.c
  '';

  runixRules = pkgs.writeTextDir "lib/udev/rules.d/90-runix.rules" ''
    SUBSYSTEM=="sound", GROUP="audio", MODE="0660"
    SUBSYSTEM=="drm", KERNEL=="card[0-9]*", GROUP="video", MODE="0660"
    SUBSYSTEM=="drm", KERNEL=="renderD[0-9]*", GROUP="render", MODE="0660"
    SUBSYSTEM=="input", GROUP="input", MODE="0660"
    SUBSYSTEM=="block", GROUP="disk", MODE="0660"
    ${cfg.extraRules}
  '';
  zeroRules = pkgs.writeTextDir "lib/udev/rules.d/99-libudev-zero.rules" ''
    RUN+="${zeroHelper}/bin/libudev-zero-helper"
  '';

  packages = [ cfg.package ] ++ cfg.packages ++ [
    runixRules
    zeroRules
  ];
  # One directory of every package's files, later packages winning.
  merge =
    name: subdirectory:
    pkgs.runCommand name { } ''
      mkdir -p "$out"
      for pkg in ${lib.escapeShellArgs packages}; do
        for dir in "$pkg"/lib/udev/${subdirectory} "$pkg"/var/lib/udev/${subdirectory} "$pkg"/etc/udev/${subdirectory}; do
          [ -d "$dir" ] || continue
          for file in "$dir"/*; do
            [ -f "$file" ] && ln -sfn "$file" "$out/''${file##*/}"
          done
        done
      done
    '';
  rules = merge "runix-udev-rules" "rules.d";
  hwdb = merge "runix-udev-hwdb" "hwdb.d";
  udevadm = "${cfg.package}/bin/udevadm";
in
{
  options = {
    runix.deviceManager = lib.mkOption {
      type = lib.types.enum [
        "mdevd"
        "udevd"
      ];
      default = "mdevd";
      description = ''
        What handles device events. mdevd is small and enough for most
        systems; udevd (eudev) is for programs that need real udev, such as
        NetworkManager.
      '';
    };

    services.udevd = {
      enable = lib.mkOption {
        type = lib.types.bool;
        default = config.runix.deviceManager == "udevd";
        defaultText = lib.literalExpression ''config.runix.deviceManager == "udevd"'';
        description = "Whether to run udevd (eudev) for device event management.";
      };
      package = lib.mkOption {
        type = lib.types.package;
        default = pkgs.eudev;
        defaultText = lib.literalExpression "pkgs.eudev";
        description = "The udev implementation.";
      };
      packages = lib.mkOption {
        type = lib.types.listOf lib.types.package;
        default = [ ];
        description = "Packages whose lib/udev/rules.d and hwdb.d are added.";
      };
      extraRules = lib.mkOption {
        type = lib.types.lines;
        default = "";
        description = "Additional udev rules.";
      };
    };

    runix.build.deviceServices = lib.mkOption {
      type = lib.types.listOf lib.types.str;
      internal = true;
      description = "The services after which every device is known; empty without a device manager.";
    };
  };

  config = lib.mkMerge [
    {
      assertions = [
        {
          assertion = !(cfg.enable && config.services.mdevd.enable);
          message = "services.udevd and services.mdevd cannot both run; pick one with runix.deviceManager";
        }
      ];
      runix.build.deviceServices =
        lib.optional config.services.mdevd.enable "mdevd-coldplug"
        ++ lib.optional cfg.enable "udev-trigger";
    }
    (lib.mkIf cfg.enable {
      # The groups eudev's own rules give devices to; mdevd.nix has the rest
      # (audio, disk, input, render, tty, video).
      runix.groups = {
        lp.gid = lib.mkDefault 7;
        kmem.gid = lib.mkDefault 15;
        dialout.gid = lib.mkDefault 20;
        cdrom.gid = lib.mkDefault 24;
        tape.gid = lib.mkDefault 25;
        kvm.gid = lib.mkDefault 36;
        clock.gid = lib.mkDefault 305;
        sgx.gid = lib.mkDefault 306;
      };
      runix.packages = [ cfg.package ];
      runix.preparationScripts = [
        ''
          mkdir -p /etc/udev /var/lib/udev
          ln -sfn ${rules} /etc/udev/rules.d
          ln -sfn ${hwdb} /etc/udev/hwdb.d
        ''
      ];
      runix.services = {
        udevd = {
          script = ''
            ${udevadm} hwdb --update || true
            exec ${cfg.package}/bin/udevd
          '';
          check = "test -S /run/udev/control";
          path = [ pkgs.kmod ];
        };
        udev-trigger = {
          script = ''
            rm -f /run/udev-trigger-ready
            ${udevadm} trigger --action=add --type=subsystems
            ${udevadm} trigger --action=add --type=devices
            ${udevadm} settle --timeout=60 || true
            touch /run/udev-trigger-ready
            exec ${pkgs.coreutils}/bin/sleep infinity
          '';
          after = [ "udevd" ];
          check = "test -e /run/udev-trigger-ready";
          finish = "rm -f /run/udev-trigger-ready";
        };
      };
    })
  ];
}
