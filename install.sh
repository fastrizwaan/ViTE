#!/bin/bash

# ViTE Installation Script
# Builds and installs the Virtual Text Editor with desktop integration

set -e  # Exit on any error

echo "Building and installing ViTE..."

# Create the build directory, or switch an existing one to an optimized build
echo "Setting up build directory..."
if [ -f "build/meson-private/coredata.dat" ]; then
    meson setup --reconfigure --buildtype=release build
else
    meson setup --buildtype=release build
fi

# Recompile the project
echo "Compiling ViTE..."
ninja -C build

# Install the application
echo "Installing ViTE..."
sudo ninja -C build install

# Update icon cache and desktop database
echo "Updating icon cache and desktop database..."
sudo gtk-update-icon-cache -f -t /usr/local/share/icons/hicolor
sudo update-desktop-database /usr/local/share/applications

echo "Installation complete!"
echo ""
echo "You can now:"
echo "- Run 'vite' from the command line"
echo "- Find 'Virtual Text Editor' in your applications menu"
echo ""
echo "To uninstall, you can run: sudo ninja -C build uninstall"