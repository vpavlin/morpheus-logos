{
  description = "morpheus_client: a Morpheus consumer in Basecamp (Morpheus's consumer node + a local wallet + an OpenAI-compatible API), traffic over Logos Delivery via morpheus_bridge_core.";

  inputs = {
    logos-module-builder.url = "github:logos-co/logos-module-builder/3a64943fe6827bab4c4686fb35c37d24d5df0710";   # tag 0.3.3 (Basecamp 0.3.2)
    morpheus_bridge_core.url = "github:vpavlin/morpheus-logos/b4a98b4e8909f33bec35ad4a415283d6965868a3?dir=bridge_core";
  };

  outputs = inputs@{ logos-module-builder, ... }:
    let
      # Morpheus's own consumer node: the official v7.20.0 proxy-router release binaries, pinned by hash
      router = {
        "x86_64-linux" = builtins.fetchurl { url = "https://github.com/MorpheusAIs/Morpheus-Lumerin-Node/releases/download/v7.20.0/linux-x86_64-morpheus-router-7.20.0"; sha256 = "sha256-zPuunVfg7s7rVV3kCXCefk7t44WlIZZKhOR6bi7/Ql4="; };
        "aarch64-linux" = builtins.fetchurl { url = "https://github.com/MorpheusAIs/Morpheus-Lumerin-Node/releases/download/v7.20.0/linux-arm64-morpheus-router-7.20.0"; sha256 = "sha256-QuEUaMdcBCR91Y+l9y61O3eYbej2hafELJGSsgKP3DM="; };
        "aarch64-darwin" = builtins.fetchurl { url = "https://github.com/MorpheusAIs/Morpheus-Lumerin-Node/releases/download/v7.20.0/mac-arm64-morpheus-router-7.20.0"; sha256 = "sha256-WNps0pUO3J2maoCW8cVHbgMOAZ76gKzvr+1NrZEb/9w="; };
      };
    in
    logos-module-builder.lib.mkLogosModule {
      src = ./.;
      configFile = ./metadata.json;
      flakeInputs = inputs;
      # ship the consumer node next to the plugin; the module copies it into its data dir and runs it
      postInstall = ''
        case "$system" in
          x86_64-linux) r=${router."x86_64-linux"} ;;
          aarch64-linux) r=${router."aarch64-linux"} ;;
          aarch64-darwin) r=${router."aarch64-darwin"} ;;
          *) echo "no Morpheus consumer node for $system"; exit 1 ;;
        esac
        mkdir -p $out/lib
        install -m 0755 "$r" $out/lib/morpheus-router
      '';
    };
}
