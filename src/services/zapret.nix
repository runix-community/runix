# zapret: gets past deep packet inspection that blocks or slows sites, such as
# YouTube and Discord in Russia. nfqws rewrites the first packets of matching
# connections so the inspection cannot read them; the rest of the traffic is
# untouched. Which strategy gets through depends on the provider, so by default
# it tries the strategies from github:kartavkun/zapret-discord-youtube (Linux
# versions of Flowseal's) until GitHub and YouTube load, and remembers the one
# that worked.
{
  config,
  lib,
  pkgs,
  ...
}:
let
  cfg = config.runix.systemServices.zapret;

  flowseal = pkgs.fetchFromGitHub {
    owner = "Flowseal";
    repo = "zapret-discord-youtube";
    rev = "2401b7a13837139b0265632464ba563dddbf80d8";
    hash = "sha256-/MjMxKemN5qKbEMEkLzF0jTAlOv4EwnHwmrmWotbqXw=";
  };
  kartavkun = pkgs.fetchFromGitHub {
    owner = "kartavkun";
    repo = "zapret-discord-youtube";
    rev = "9f475b3d6183e820b3d1c852896f3a14b38f4205";
    hash = "sha256-SFwTuzhW80zahztrqy0F/Bprdjr5X++tWNUemlwdikA=";
  };
  bin = "${flowseal}/bin";
  # Flowseal's lists, plus the user lists every strategy reads.
  lists = pkgs.runCommand "zapret-lists" { } ''
    mkdir $out
    cp ${flowseal}/lists/* $out/
    cp ${
      userList "zapret-hosts" (cfg.hosts ++ lib.optionals cfg.github github)
    } $out/list-general-user.txt
    cp ${userList "zapret-exclude" cfg.excludeHosts} $out/list-exclude-user.txt
    echo 203.0.113.113/32 > $out/ipset-exclude-user.txt
  '';
  # One file of nfqws arguments per strategy, "general" first.
  strategies = pkgs.runCommand "zapret-strategies" { } ''
    mkdir $out
    for file in ${kartavkun}/configs/general*; do
      [ -f "$file" ] || continue
      name=$(basename "$file" | tr -cs 'A-Za-z0-9' - | sed 's/-$//')
      [ "$name" = general ] && name=00-general
      awk '/^NFQWS_OPT="/ { on = 1; sub(/^NFQWS_OPT="/, "") } on { if ($0 ~ /^"$/) { on = 0; next } print }' "$file" |
        sed -e "s|/opt/zapret/files/fake/|${bin}/|g" -e "s|/opt/zapret/hostlists/|${lists}/|g" \
          -e 's|\$GAME_FILTER_TCP|12|g' -e 's|\$GAME_FILTER_UDP|12|g' |
        tr -d '"' > "$out/$name"
    done
  '';
  # Hosts to add or leave alone, beside Flowseal's lists. Never empty, since
  # nfqws treats an empty list as "every host".
  userList =
    name: hosts:
    pkgs.writeText name (lib.concatLines (if hosts == [ ] then [ "domain.invalid" ] else hosts));
  # GitHub is throttled in Russia too, and Nix fetches flakes from it.
  github = [
    "github.com"
    "githubusercontent.com"
    "githubassets.com"
    "github.io"
  ];

  ports = lib.concatStringsSep ", ";
  queue = 200;
  # Set by nfqws on packets it sends itself, so they are not queued again.
  mark = "0x40000000";
  rules = pkgs.writeText "zapret.nft" ''
    table inet zapret {
      chain postrouting {
        type filter hook postrouting priority srcnat + 1; policy accept;
        meta mark & ${mark} == ${mark} return
        tcp dport { ${ports cfg.tcpPorts} } ct original packets 1-9 queue flags bypass to ${toString queue}
        udp dport { ${ports cfg.udpPorts} } ct original packets 1-9 queue flags bypass to ${toString queue}
      }
      chain prerouting {
        type filter hook prerouting priority dstnat + 1; policy accept;
        tcp sport { ${ports cfg.tcpPorts} } ct reply packets 1-3 queue flags bypass to ${toString queue}
      }
    }
  '';
  nft = "${pkgs.nftables}/bin/nft";
in
{
  options.runix.systemServices.zapret = {
    enable = lib.mkEnableOption ''
      zapret, which gets past censorship that inspects traffic, as in Russia.
      It unblocks YouTube, Discord and the sites in Flowseal's lists. If they
      still do not load, see `sudo tail /var/log/runit/zapret/current` for the
      strategies it tried'';
    hosts = lib.mkOption {
      type = lib.types.listOf lib.types.str;
      default = [ ];
      example = [ "rutracker.org" ];
      description = "More blocked sites to unblock. Subdomains are included.";
    };
    github = lib.mkOption {
      type = lib.types.bool;
      default = true;
      description = "Unblock GitHub too, where Nix fetches flakes such as Runix and nixpkgs.";
    };
    whenBlocked = lib.mkOption {
      type = lib.types.bool;
      default = false;
      description = ''
        Turn on only when GitHub is blocked or slow: once the network is up,
        download a little from GitHub, and stay idle if that works. The live
        installer uses this, so it changes nothing where nothing is blocked.
      '';
    };
    excludeHosts = lib.mkOption {
      type = lib.types.listOf lib.types.str;
      default = [ ];
      description = "Sites zapret must leave alone, for ones that break with it.";
    };
    tcpPorts = lib.mkOption {
      type = lib.types.listOf lib.types.str;
      default = [
        "80"
        "443"
        "2053"
        "2083"
        "2087"
        "2096"
        "8443"
      ];
      description = "TCP ports whose connections go through nfqws.";
    };
    udpPorts = lib.mkOption {
      type = lib.types.listOf lib.types.str;
      default = [
        "443"
        "19294-19344"
        "50000-50100"
      ];
      description = "UDP ports whose connections go through nfqws: QUIC and Discord voice.";
    };
    strategy = lib.mkOption {
      type = lib.types.nullOr (lib.types.listOf lib.types.str);
      default = null;
      example = [
        "--filter-tcp=443 --hostlist-domains=youtube.com --dpi-desync=multisplit --dpi-desync-split-pos=1"
      ];
      description = ''
        nfqws profiles to use always, joined with --new. Without them, the
        strategies from kartavkun/zapret-discord-youtube are tried until one
        works, and the choice is kept in /var/lib/zapret/strategy. Payload
        files are in ${"$"}{flowseal}/bin; see `nfqws --help`.
      '';
    };
  };

  config = lib.mkIf cfg.enable {
    runix.packages = [ pkgs.zapret ];

    runix.services.zapret = {
      path = [
        pkgs.curl
        pkgs.iproute2
        pkgs.gawk
        pkgs.gnugrep
      ];
      script = ''
        # Bytes per second from a real GitHub download; throttling lets the
        # first few kilobytes through and then stalls.
        github_speed() {
          curl -sL -o /dev/null --connect-timeout 8 --max-time 10 -w '%{size_download} %{time_total}' \
            https://codeload.github.com/runix-community/runix/tar.gz/refs/heads/main 2>/dev/null |
            awk '{ if ($2 > 0) printf "%d", $1 / $2; else print 0 }'
        }
        github_works() { [ "$(github_speed)" -ge 102400 ]; }
        youtube_works() { curl -fsS -o /dev/null --connect-timeout 5 --max-time 8 https://www.youtube.com/ 2>/dev/null; }

        until ip route show default | grep -q .; do sleep 3; done
        ${lib.optionalString cfg.whenBlocked ''
          if github_works; then
            echo "zapret: GitHub works, staying off"
            exec sleep infinity
          fi
          echo "zapret: GitHub is blocked or slow, turning on"
        ''}
        ${pkgs.kmod}/bin/modprobe -qa nfnetlink_queue nft_queue nf_conntrack || true
        # Without this, conntrack drops the overlapping packets nfqws sends.
        echo 1 > /proc/sys/net/netfilter/nf_conntrack_tcp_be_liberal
        ${nft} delete table inet zapret 2>/dev/null || true
        ${nft} -f ${rules}

        nfqws() {
          ${pkgs.zapret}/bin/nfqws --qnum=${toString queue} --dpi-desync-fwmark=${mark} --uid=65534:65534 "$@"
        }
        ${
          if cfg.strategy != null then
            "exec ${pkgs.zapret}/bin/nfqws --qnum=${toString queue} --dpi-desync-fwmark=${mark} --uid=65534:65534 ${lib.concatStringsSep " --new " cfg.strategy}"
          else
            ''
              pid=""
              start() {
                local args
                read -ra args < <(tr '\n' ' ' < "${strategies}/$1")
                nfqws "''${args[@]}" &
                pid=$!
                sleep 2
                kill -0 "$pid" 2>/dev/null
              }
              stop() { kill "$pid" 2>/dev/null; wait "$pid" 2>/dev/null; pid=""; }

              mkdir -p /var/lib/zapret
              saved=$(cat /var/lib/zapret/strategy 2>/dev/null)
              order=()
              [ -f "${strategies}/$saved" ] && order+=("$saved")
              for file in ${strategies}/*; do
                name=$(basename "$file")
                [ "$name" = "$saved" ] || order+=("$name")
              done

              chosen="" fallback=""
              for name in "''${order[@]}"; do
                start "$name" || { stop; continue; }
                if github_works; then
                  if youtube_works; then chosen=$name; break; fi
                  [ -n "$fallback" ] || fallback=$name
                  echo "zapret: $name: GitHub works, YouTube does not"
                else
                  echo "zapret: $name: GitHub still blocked"
                fi
                stop
              done
              if [ -z "$chosen" ] && [ -n "$fallback" ]; then
                chosen=$fallback
                start "$chosen"
              fi
              if [ -n "$chosen" ]; then
                echo "$chosen" > /var/lib/zapret/strategy
                echo "zapret: using $chosen"
              else
                echo "zapret: no strategy got through; using 00-general"
                start 00-general
              fi

              # Blocking changes; choose again when GitHub stops working.
              while kill -0 "$pid" 2>/dev/null; do
                sleep 600
                if [ -n "$chosen" ] && ! github_works; then
                  echo "zapret: $chosen stopped working, choosing again"
                  stop
                  exit 1
                fi
                # Nothing worked: try them all again in an hour.
                if [ -z "$chosen" ] && [ "$SECONDS" -ge 3600 ]; then
                  stop
                  exit 1
                fi
              done
            ''
        }
      '';
      # Traffic passes untouched while nfqws is down ("bypass"), but the
      # rules are removed anyway.
      finish = "${nft} delete table inet zapret 2>/dev/null || true";
    };
  };
}
