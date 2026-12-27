{
  description = "splash: interactive shell completion driven by self-describing binaries";

  inputs = {
    nixpkgs.url = "nixpkgs";
  };

  outputs = { self, nixpkgs }:
    let
      systems = [ "aarch64-darwin" "x86_64-darwin" "aarch64-linux" "x86_64-linux" ];
      forAllSystems = nixpkgs.lib.genAttrs systems;
    in
    {
      packages = forAllSystems (system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
        in
        {
          default = pkgs.stdenv.mkDerivation {
            pname = "splash";
            version = "0.1.0";
            src = self;

            buildPhase = ''
              runHook preBuild
              $CC -std=c99 -O2 -Wall -Wextra -Werror $CFLAGS -o splash splash_menu.c splash_ask.c
              runHook postBuild
            '';

            doCheck = true;
            checkPhase = ''
              runHook preCheck
              sh ./test.sh
              runHook postCheck
            '';

            installPhase = ''
              runHook preInstall
              install -Dm755 splash "$out/bin/splash"
              install -Dm644 splash.zsh "$out/share/splash/splash.zsh"
              runHook postInstall
            '';

            meta = with pkgs.lib; {
              description = "Interactive shell completion driven by self-describing binaries";
              mainProgram = "splash";
              platforms = platforms.unix;
            };
          };
        });
    };
}
