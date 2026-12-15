mod cli;
mod contract;
mod engine;
mod native;
mod runtime;
mod screen;
mod terminal;

fn main() {
    let code = match cli::parse(std::env::args().skip(1)) {
        Ok(cli::Command::Help) => {
            println!("{}", cli::HELP);
            0
        }
        Ok(cli::Command::Checked) => 0,
        Ok(cli::Command::Run(opts)) => runtime::run(opts),
        Ok(cli::Command::List(opts, args)) => cli::list_modules(opts, args),
        Err(error) => {
            eprintln!("参数错误：{error}\n使用 --help 查看用法。");
            2
        }
    };
    std::process::exit(code);
}
