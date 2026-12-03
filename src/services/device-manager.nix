{
  config,
  lib,
  ...
}:
{
  options.runix.systemServices.deviceManager.enable =
    lib.mkEnableOption "device event handling with runix.deviceManager";
  config = lib.mkIf config.runix.systemServices.deviceManager.enable {
    services.mdevd.enable = lib.mkIf (config.runix.deviceManager == "mdevd") true;
    services.udevd.enable = lib.mkIf (config.runix.deviceManager == "udevd") true;
  };
}
