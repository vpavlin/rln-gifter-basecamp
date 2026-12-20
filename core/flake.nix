{
  description = "rln_gifter_core: your own RLN membership gifter, run from Basecamp";

  inputs = {
    # Basecamp 0.4.x modules are built with builder 0.3.1 (release tag).
    logos-module-builder.url = "github:logos-co/logos-module-builder/0.3.1";
    # Dependencies: only their LIDL contracts are used at build time. Basecamp installs and loads
    # them with this module. Pinned at the RLN 0.4.0 release (allocator 0.1.3, rln 0.20.3, lez 6.3.2).
    libp2p_module.url = "github:logos-co/logos-libp2p-module/v1.1.2";
    membership_allocation_module.url = "github:logos-co/logos-membership-allocation-module/rln-0.4.0";
    rln_module.url = "github:logos-co/logos-rln-module/rln-0.4.0";
    rln_lez_module.url = "github:logos-co/logos-rln-lez-module/rln-0.4.0";
  };

  outputs = inputs@{ logos-module-builder, ... }:
    logos-module-builder.lib.mkLogosModule {
      src = ./.;
      configFile = ./metadata.json;
      flakeInputs = inputs;
    };
}
