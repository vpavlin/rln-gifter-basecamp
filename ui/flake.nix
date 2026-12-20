{
  description = "RLN Gifter: pure-QML Basecamp view over rln_gifter_core";

  inputs = {
    logos-module-builder.url = "github:logos-co/logos-module-builder/0.3.1";
    # The core this view was built and tested with. Local path while unpublished; a github ref once pushed.
    rln_gifter_core.url = "github:vpavlin/rln-gifter-basecamp/22278568cc4ec5ebc805d9aef2d718bc6683d322?dir=core";
    rln_gifter_core.inputs.logos-module-builder.follows = "logos-module-builder";
  };

  outputs = inputs@{ logos-module-builder, ... }:
    logos-module-builder.lib.mkLogosQmlModule {
      src = ./.;
      configFile = ./metadata.json;
      flakeInputs = inputs;
    };
}
