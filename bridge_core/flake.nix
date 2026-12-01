{
  description = "morpheus_bridge_core: Morpheus proxy-router connections tunnelled over Logos Delivery (Basecamp 0.3 core module).";

  inputs = {
    logos-module-builder.url = "github:logos-co/logos-module-builder/3a64943fe6827bab4c4686fb35c37d24d5df0710";   # tag 0.3.3 (pairs with Basecamp 0.3.2)
    delivery_module.url = "github:logos-co/logos-delivery-module/v0.4.0";
  };

  outputs = inputs@{ logos-module-builder, ... }:
    logos-module-builder.lib.mkLogosModule {
      src = ./.;
      configFile = ./metadata.json;
      flakeInputs = inputs;
    };
}
