# Prints a tour list that covers the whole map: one stop every 700 m, 4 s each, at changing hours and weathers.
# usage: perl gridtour.pl > tour_grid.txt
my ($n, @hours) = (0, 7, 12, 18, 23); my @weather = (0, 1, 4, 5, 8, 9, 10, 13, 16, 18, 19);
print "# The whole map, one stop every 700 m (made by gridtour.pl). NO-GROUND = sea. Read \"fps\", \"worst\" and \"still-loading\".\n";
for (my $y = 2800; $y >= -2800; $y -= 700) { for (my $i = 0; $i < 9; ++$i) { my $x = -2800 + 700 * (($y / 700) % 2 ? $i : 8 - $i);
  printf "  4  %7.1f %7.1f  60.0  %3d  %2d 00  %2d  %d %d\n", $x, $y, ($n * 90) % 360, $hours[$n % 4], $weather[$n % 11], $x, $y; ++$n; } }
