# The desktop live image: blxshell on zwwm, signed in as "runix" (password
# "runix") at boot, with the installer one click away. tty1 keeps the console
# installer, and the "console only" boot entry skips the desktop.
{
  config,
  lib,
  pkgs,
  ...
}:
let
  terminal = lib.getExe config.programs.blxshell.terminal;
  # The installer needs root; the live user may sudo without a password.
  install = pkgs.writeShellScript "runix-install-launcher" ''
    exec /run/wrappers/bin/sudo /run/current-system/sw/bin/runix-mirrors exec \
      /run/current-system/sw/bin/runix-installer
  '';
  launcher = pkgs.makeDesktopItem {
    name = "runix-install";
    desktopName = "Install Runix";
    comment = "Install Runix on this computer";
    exec = "${terminal} -e ${install}";
    icon = "system-software-install";
    categories = [ "System" ];
  };
in
{
  runix.iso.desktop = true;

  runix.desktop.enable = true;
  programs.firefox.enable = true;
  programs.hyprland.enable = false;
  programs.zwwm.enable = true;
  programs.blxshell = {
    enable = true;
    greeter = {
      enable = true;
      syncUser = "runix";
      zwwmPackage = pkgs.zwwm;
      autoLogin.user = "runix";
    };
  };

  runix.groups.wheel.gid = 1;
  runix.users.runix = {
    uid = 1000;
    gid = 100;
    description = "Live user";
    extraGroups = [
      "wheel"
      "audio"
      "input"
      "render"
      "video"
    ];
    # "runix", for the login screen after logging out.
    passwordHash = "$6$runixlive$bVgB/2JqIjzFB3U/QgoNTME9qPPdcdrvOLzycUeB2zehBMSkdbEZnb.1PYLo9KDICzQO/GJeBuYN4Vg52QnZ5/";
  };
  programs.sudo = {
    enable = true;
    extraConfig = "runix ALL=(ALL:ALL) NOPASSWD: ALL";
  };
  runix.preparationScripts = [ "install -d -m 0700 -o 1000 -g 100 /home/runix" ];

  runix.packages = [ launcher ];

  # "console only": no desktop, just the installer on tty1.
  runix.services.greetd.command = lib.mkForce (
    toString (
      pkgs.writeShellScript "runix-live-greetd" ''
        if ${pkgs.gnugrep}/bin/grep -qw runix.console /proc/cmdline; then
          exec ${pkgs.coreutils}/bin/sleep infinity
        fi
        exec ${pkgs.greetd.greetd or pkgs.greetd}/bin/greetd --config /etc/greetd/config.toml
      ''
    )
  );
}
