# epub to markdown converter and markdown reader

This project contains a couple of programs:
1. **epub2md**: An epub to markdown converter
2. **mdreader**: A markdown reader

## Building the applications

```shell
make
```

## Using the applications

**epub2md** automatically generates a YAML front matter containing links to navigate the resulting markdown document. Usage:
```shell
Usage: build/epub2md [options] <book.epub>
Options:
  --heading-depth N, -d N  Include headings up to level N (1-6, default: 2)
  --no-headings            Do not emit YAML heading front matter
Arguments:
  <book.epub>              Input EPUB file path
```

**mdreader** usage:
```shell
Usage: build/mdreader <book.md>
Arguments:
  <book.md>  Input Markdown file path (optional YAML front matter supported)
```

## Acknowledgments

This project makes use of the following excellent open-source libraries:

* [fkYAML](https://github.com/fktn-k/fkYAML) – A fast and easy-to-use YAML library for C++. Licensed under the **MIT License**.
* [pugixml](https://github.com/zeux/pugixml) – A light-weight, simple and fast XML parser for C++ with XPath support. Licensed under the **MIT License**.

We are grateful to the maintainers and contributors of these projects for their invaluable work.

