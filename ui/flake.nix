{
  description = "RLN Gifter: Basecamp app over rln_gifter_core, with a backend that takes rln.gift.claim links";

  inputs = {
    # The builder that carries "backend": "module" and an app's provides (with "web") into the package.
    logos-module-builder.url = "github:logos-co/logos-module-builder/c1572d8fab858151e2547c752a856dc96215c290";
    # The core this view was built and tested with.
    rln_gifter_core.url = "github:vpavlin/rln-gifter-basecamp/50531b99cb7c314ecdb42b14af1351ac3389d5b5?dir=core";
    rln_gifter_core.inputs.logos-module-builder.follows = "logos-module-builder";
    # contracts/intents.lidl, for the backend's modules().bind_intents(): the file only.
    logos-intents-module = {
      url = "github:logos-co/logos-intents-module";
      inputs.logos-module-builder.follows = "logos-module-builder";
    };
  };

  outputs = inputs@{ logos-module-builder, ... }:
    logos-module-builder.lib.mkLogosQmlModule {
      src = ./.;
      configFile = ./metadata.json;
      flakeInputs = inputs;
    };
}
