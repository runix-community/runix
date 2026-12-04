{
  config,
  lib,
  pkgs,
  ...
}:
let
  cfg = config.runix;
  iso = cfg.iso;
  # runix.iso.fileName with its fields filled in.
  fileName =
    builtins.replaceStrings
      [ "{name}" "{date}" "{time}" "{rev}" "{version}" "{system}" ]
      [
        iso.name
        iso.build.date
        iso.build.time
        iso.build.rev
        iso.build.version
        pkgs.stdenv.hostPlatform.system
      ]
      iso.fileName;

  storageModules = [
    "ahci"
    "ata_piix"
    "cdrom"
    "ehci_pci"
    "isofs"
    "loop"
    "nvme"
    "overlay"
    "sd_mod"
    "sr_mod"
    "squashfs"
    "uas"
    "usb_storage"
    "virtio_scsi"
    "xhci_pci"
  ];

  installerWith =
    gui:
    pkgs.callPackage ../pkgs/runix-installer {
      runix-install = pkgs.callPackage ../pkgs/runix-install { };
      flakeUrl = iso.installerFlake;
      logPasteUrl = iso.logPasteUrl;
      inherit gui;
      inherit (iso.installer) translations language settings;
    };
  installer = installerWith false;
  # The same installer in a window, for the desktop image.
  installerGui = installerWith true;

  session = pkgs.writeShellScript "runix-live-session" ''
    . /etc/profile
    export HOME=/root USER=root
    cd /root
    # runix.proxy=URL on the kernel command line reaches Nix and curl here.
    runix-mirrors exec ${lib.getExe installer} || true
    exec ${pkgs.bashInteractive}/bin/bash --login
  '';
  shell = pkgs.writeShellScript "runix-live-shell" ''
    . /etc/profile
    export HOME=/root USER=root
    cd /root
    exec ${pkgs.bashInteractive}/bin/bash --login
  '';
  agetty =
    program: arguments:
    "${pkgs.util-linux}/bin/agetty --noclear --noissue --skip-login --login-program ${program} ${arguments}";

  # What a console installer can need: Wi-Fi and wired network cards, and the
  # GPUs whose drivers take over the console. Everything else in
  # linux-firmware (phone SoCs, data-center NICs, NVIDIA GSP, audio DSPs) is
  # left out; it is most of the package's 1.8 GiB.
  installerFirmwarePaths = [
    # Wi-Fi
    "intel/iwlwifi"
    "iwlwifi-*"
    "ath9k_htc"
    "ath10k"
    "ath11k"
    "ath12k"
    "ath6k"
    "ar*.fw"
    "htc_*.fw"
    "mediatek"
    "rtw88"
    "rtw89"
    "rtlwifi"
    "brcm"
    "cypress"
    # Wired
    "rtl_nic"
    "tigon"
    "bnx2"
    # Graphics
    "amdgpu"
    "i915"
    "xe"
    "radeon"
  ];
  installerFirmware = pkgs.runCommand "runix-installer-firmware" { } ''
    mkdir -p "$out/lib/firmware"
    cd ${pkgs.linux-firmware}/lib/firmware
    shopt -s nullglob
    for path in ${lib.concatStringsSep " " installerFirmwarePaths}; do
      # Names missing from this linux-firmware release are skipped.
      [ -e "$path" ] || [ -L "$path" ] || continue
      cp -a --parents "$path" "$out/lib/firmware/"
    done
  '';
  firmwarePackages = {
    none = [ ];
    installer = [
      installerFirmware
      # Wi-Fi channel and power rules; not part of linux-firmware.
      pkgs.wireless-regdb
    ];
    full = [ pkgs.linux-firmware ];
  };

  closure = pkgs.closureInfo { rootPaths = [ cfg.build.system ]; };
  compressionArguments =
    if iso.compression == "xz" then
      "-comp xz -Xbcj ${if pkgs.stdenv.hostPlatform.isAarch64 then "arm64" else "x86"} -Xdict-size 100%"
    else
      "-comp zstd -Xcompression-level ${toString iso.compressionLevel}";
  store =
    pkgs.runCommand "runix-live-store.squashfs" { nativeBuildInputs = [ pkgs.squashfsTools ]; }
      ''
        cp ${closure}/registration nix-path-registration
        mksquashfs nix-path-registration $(cat ${closure}/store-paths) "$out" \
          -no-hardlinks -keep-as-directory -all-root -root-mode 0755 \
          -b 1048576 ${compressionArguments} \
          -processors "$NIX_BUILD_CORES"
      '';

  bootEntry = title: extraParameters: ''
    /${title}
    protocol: linux
    path: boot():/boot/kernel
    module_path: boot():/boot/initrd
    cmdline: ${
      lib.concatStringsSep " " (
        [ "init=${cfg.build.system}/init" ] ++ cfg.kernel.parameters ++ extraParameters
      )
    }
  '';
  limineConfig = pkgs.writeText "runix-live-limine.conf" ''
    timeout: ${toString iso.timeout}

    ${bootEntry "Runix Installer" [ ]}
    ${bootEntry "Runix Installer (safe graphics)" [ "nomodeset" ]}
    ${bootEntry "Runix Installer (copy to RAM, remove the USB after boot)" [ "runix.toram" ]}
    ${lib.optionalString iso.desktop (
      bootEntry "Runix Installer (console only, no desktop)" [ "runix.console" ]
    )}
  '';

  # x86_64 boots from BIOS and UEFI; aarch64 from UEFI only.
  bios = pkgs.stdenv.hostPlatform.isx86_64;
  efiFile = if pkgs.stdenv.hostPlatform.isAarch64 then "BOOTAA64.EFI" else "BOOTX64.EFI";
  biosBoot = lib.optionalString bios "-b boot/limine/limine-bios-cd.bin -no-emul-boot -boot-load-size 4 -boot-info-table";
  limineFiles =
    lib.optionals bios [
      "limine-bios.sys"
      "limine-bios-cd.bin"
    ]
    ++ [
      "limine-uefi-cd.bin"
      efiFile
    ];

  image =
    pkgs.runCommand fileName
      {
        nativeBuildInputs = [
          iso.liminePackage
          pkgs.xorriso
        ];
      }
      ''
        limine_files=${iso.liminePackage}/share/limine
        for file in ${lib.concatStringsSep " " limineFiles}; do
          if [ ! -e "$limine_files/$file" ]; then
            echo "runix.iso.liminePackage has no $file; it must be built with ${
              if bios then "BIOS, CD, and UEFI" else "CD and UEFI"
            } support" >&2
            exit 1
          fi
        done

        mkdir -p iso_root/boot/limine iso_root/EFI/BOOT iso_root/runix
        cp -L ${cfg.build.system}/kernel ${cfg.build.system}/initrd iso_root/boot/
        theme=${pkgs.callPackage ../pkgs/runix-boot-theme { }}/limine
        cp $theme/background.png iso_root/boot/limine/background.png
        { cat $theme/theme.conf
          echo 'wallpaper: boot():/boot/limine/background.png'
          cat ${limineConfig}; } > iso_root/boot/limine/limine.conf
        cp ${
          lib.concatMapStringsSep " " (file: "\"$limine_files\"/${file}") (
            lib.filter (file: file != efiFile) limineFiles
          )
        } iso_root/boot/limine/
        cp "$limine_files"/${efiFile} iso_root/EFI/BOOT/
        cp ${store} iso_root/runix/nix-store.squashfs

        mkdir -p "$out/iso"
        xorriso -as mkisofs -iso-level 3 -r -J \
          -V ${lib.escapeShellArg iso.volumeId} ${biosBoot} \
          --efi-boot boot/limine/limine-uefi-cd.bin -efi-boot-part --efi-boot-image \
          --protective-msdos-label \
          -o "$out/iso/${fileName}" iso_root
        ${lib.optionalString bios ''limine bios-install "$out/iso/${fileName}"''}
      '';
in
{
  options.runix.iso = {
    enable = lib.mkEnableOption "the bootable live installer image";
    desktop = lib.mkEnableOption ''
      a boot entry without the desktop (runix.console), for desktop live
      images such as profiles/live-desktop.nix'';
    name = lib.mkOption {
      type = lib.types.strMatching "[A-Za-z0-9._-]+";
      default = "live";
      description = "The image's name, as {name} in fileName.";
    };
    fileName = lib.mkOption {
      type = lib.types.str;
      default = "runix-{name}-{system}.iso";
      example = "runix-{name}-{version}-{date}-{system}.iso";
      description = ''
        The ISO's file name. Fields: {name}, {system}, and from `build`:
        {version}, {date} (YYYYMMDD), {time} (HHMM) and {rev}. The date and
        time are the commit's, so a build stays reproducible.
      '';
    };
    build = {
      version = lib.mkOption {
        type = lib.types.str;
        default = "unstable";
        description = "Release version, as {version}.";
      };
      date = lib.mkOption {
        type = lib.types.str;
        default = "unknown";
        description = "Commit date, YYYYMMDD, as {date}. The flake sets it.";
      };
      time = lib.mkOption {
        type = lib.types.str;
        default = "0000";
        description = "Commit time, HHMM UTC, as {time}. The flake sets it.";
      };
      rev = lib.mkOption {
        type = lib.types.str;
        default = "unknown";
        description = "Short commit hash, as {rev}; \"dirty\" for uncommitted changes.";
      };
    };
    volumeId = lib.mkOption {
      type = lib.types.strMatching "[A-Z0-9_]{1,16}";
      default = "RUNIX_LIVE";
      description = "ISO volume label the initrd uses to find the boot medium.";
    };
    timeout = lib.mkOption {
      type = lib.types.ints.unsigned;
      default = 5;
      description = "Seconds before the default boot entry is selected.";
    };
    compression = lib.mkOption {
      type = lib.types.enum [
        "xz"
        "zstd"
      ];
      default = "xz";
      description = ''
        Compression of the live Nix store. xz makes the smallest image; zstd
        unpacks faster, so the live system starts programs a little sooner.
      '';
    };
    compressionLevel = lib.mkOption {
      type = lib.types.ints.between 1 22;
      default = 19;
      description = "Zstandard compression level, when `compression` is zstd.";
    };
    firmware = lib.mkOption {
      type = lib.types.enum [
        "installer"
        "full"
        "none"
      ];
      # Full: the trimmed set missed Wi-Fi chips that the full one covers.
      default = "full";
      description = ''
        Firmware in the image. `installer` covers Wi-Fi and wired network
        cards and AMD and Intel graphics; `full` is all of linux-firmware,
        about 1.8 GiB before compression. The installed system chooses its own
        firmware either way.
      '';
    };
    installerFlake = lib.mkOption {
      type = lib.types.str;
      default = "github:runix-community/runix";
      description = "Flake reference used as the runix input of installed systems.";
    };
    logPasteUrl = lib.mkOption {
      type = lib.types.str;
      default = "https://paste.rs/";
      example = "https://paste.example.org/";
      description = ''
        Where the installer uploads the log of a failed installation, only
        after the user confirms. The service must accept the log as a raw POST
        body and answer with the paste's URL.
      '';
    };
    liminePackage = lib.mkOption {
      type = lib.types.package;
      default = pkgs.limine.override { enableAll = true; };
      description = "Limine package providing the BIOS and UEFI CD boot files.";
    };

    installer = {
      language = lib.mkOption {
        type = lib.types.nullOr lib.types.str;
        default = null;
        example = "de";
        description = ''
          The language the installer starts in, by catalog code. Users can
          still switch on the welcome screen. Null starts in English.
        '';
      };
      translations = lib.mkOption {
        type = lib.types.attrsOf (lib.types.either lib.types.path lib.types.attrs);
        default = { };
        example = lib.literalExpression ''
          {
            de = ./installer-de.json;
            nl = {
              language = "Nederlands";
              strings."Welcome" = "Welkom";
            };
          }
        '';
        description = ''
          Translation catalogs for the installer, by language code: a JSON
          file or the catalog itself. A catalog maps the installer's English
          text to the translation, with "{}" where a value goes; start from
          share/runix-installer/catalog-template.json in the installer
          package. Text left out stays English.
        '';
      };
      settings =
        let
          choice =
            values: description:
            lib.mkOption {
              type = lib.types.nullOr (lib.types.enum values);
              default = null;
              inherit description;
            };
          text =
            description:
            lib.mkOption {
              type = lib.types.nullOr lib.types.str;
              default = null;
              inherit description;
            };
        in
        lib.mkOption {
          default = { };
          description = ''
            Choices the installer starts with, so a tuned ISO needs fewer
            keystrokes; every one can still be changed while installing.
          '';
          type = lib.types.submodule {
            options = {
              host = text "The host name.";
              user = text "The user name.";
              timezone = text "The time zone, like Europe/Berlin.";
              bootloader = choice [ "limine" "grub" ] "The boot loader.";
              kernel = choice [
                "default"
                "latest"
                "lts-6.12"
                "zen"
                "xanmod"
                "cachyos"
                "cachyos-lts"
                "cachyos-bore"
              ] "The kernel.";
              filesystem = choice [ "ext4" "btrfs" "zfs" ] "The root filesystem.";
              desktop = choice [
                "none"
                "blxshell-zwwm"
                "blxshell-hyprland"
                "hyprland"
                "labwc"
                "niri"
                "zwwm"
                "shojiwm"
                "driftwm"
              ] "The desktop.";
              connection = choice [ "wifi" "wired" ] "How the installed system connects.";
              extraConfiguration = lib.mkOption {
                type = lib.types.lines;
                default = "";
                example = ''
                  programs.git.enable = true;
                  runix.packages = [ pkgs.htop ];
                '';
                description = ''
                  Nix added to every installed system's configuration.nix, inside
                  its module (pkgs, lib and config are in scope).
                '';
              };
            };
          };
        };
    };
  };

  config = lib.mkIf iso.enable {
    assertions = [
      {
        assertion = pkgs.stdenv.hostPlatform.isx86_64 || pkgs.stdenv.hostPlatform.isAarch64;
        message = "runix.iso supports x86_64-linux and aarch64-linux";
      }
      {
        assertion = !cfg.virtualMachine.enable;
        message = "runix.iso and runix.virtualMachine cannot be enabled together";
      }
    ];

    runix.hostName = lib.mkDefault "runix-live";
    fileSystems."/" = {
      device = "tmpfs";
      fsType = "tmpfs";
      options = [ "mode=0755" ];
    };

    runix.initrd = {
      modules = storageModules;
      loadModules = storageModules;
    };
    runix.kernel.parameters = [
      "console=ttyS0,115200n8"
      "console=tty0"
      "loglevel=3"
    ]
    # Without its GSP firmware, nouveau takes the console over and then fails,
    # leaving a black screen. The firmware's text console works on NVIDIA.
    ++ lib.optional (iso.firmware != "full") "nouveau.modeset=0";
    runix.kernel.firmwarePackages = lib.mkForce firmwarePackages.${iso.firmware};

    # The installer only needs the default locale, not all 200 MiB of them.
    i18n.glibcLocales = lib.mkDefault (
      pkgs.glibcLocales.override {
        allLocales = false;
        locales = [ "${config.i18n.defaultLocale}/UTF-8" ];
      }
    );
    # Installs use flakes, so the bundled nixpkgs source is dead weight.
    runix.nixPath = lib.mkDefault [ ];

    runix.systemServices.wifi.enable = true;
    # Uses a mirror only if cache.nixos.org is blocked or slow.
    nix.mirrors.enable = lib.mkDefault true;
    # Unblocks GitHub where it is censored, as in Russia; idle elsewhere.
    runix.systemServices.zapret = {
      enable = lib.mkDefault true;
      whenBlocked = lib.mkDefault true;
    };
    # A rescue system reads every disk it may meet.
    runix.supportedFilesystems = [
      "ext4"
      "btrfs"
      "xfs"
      "f2fs"
      "vfat"
      "exfat"
      "ntfs3"
      "ntfs-3g"
      "nfs4"
      "cifs"
    ];
    runix.packages = [
      installer
    ]
    ++ lib.optional iso.desktop installerGui
    ++ [
      pkgs.curl
      pkgs.gptfdisk
      pkgs.pciutils
      pkgs.usbutils
      pkgs.zfs
    ];
    # The installer can create a ZFS root pool; the module only loads when it does.
    runix.kernel.modulePackages = [
      cfg.kernel.packageSet.${pkgs.zfs.kernelModuleAttribute}
    ];

    # The registration sits in the squashfs because it cannot reference itself.
    runix.activationScripts = [
      ''
        if [ -f /nix/store/nix-path-registration ]; then
          ${pkgs.nix}/bin/nix-store --load-db < /nix/store/nix-path-registration
          rm -f /nix/store/nix-path-registration
        fi
      ''
    ];

    runix.services = {
      # wpa-supplicant never becomes ready without a wireless card, and wired
      # machines still need DHCP.
      dhcpcd.after = lib.mkForce config.runix.build.deviceServices;
      installer = {
        command = agetty session "tty1 linux";
        log = false;
        after = config.runix.build.deviceServices;
      };
      live-shell = {
        command = agetty shell "tty2 linux";
        log = false;
        after = config.runix.build.deviceServices;
      };
      # Headless machines get the installer too; most PCs have no ttyS0 to open.
      installer-serial = {
        script = ''
          if ! ${pkgs.coreutils}/bin/stty -F /dev/ttyS0 >/dev/null 2>&1; then
            exec ${pkgs.coreutils}/bin/sleep infinity
          fi
          exec ${agetty session "-L 115200 ttyS0 vt100"}
        '';
        log = false;
        after = config.runix.build.deviceServices;
      };
    };

    runix.build.iso = image;
  };
}
