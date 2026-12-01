{
  description = "Morpheus over Logos: the Basecamp view over morpheus_client (status, wallet, a small chat, the OpenAI URL for AI Gateway).";

  inputs = {
    logos-module-builder.url = "github:logos-co/logos-module-builder/3a64943fe6827bab4c4686fb35c37d24d5df0710";   # tag 0.3.3 (Basecamp 0.3.2)
    morpheus_client.url = "github:vpavlin/morpheus-logos/9dff3abbd3f29f13477ed1c05eef507bdd04c705?dir=client_core";
  };

  outputs = inputs@{ logos-module-builder, ... }:
    logos-module-builder.lib.mkLogosQmlModule {
      src = ./.;
      configFile = ./metadata.json;
      flakeInputs = inputs;
    };
}
